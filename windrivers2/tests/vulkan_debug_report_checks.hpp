// SPDX-License-Identifier: MIT
// VK_EXT_debug_report: callback creation, flag filtering, the message payload,
// removal and allocator use. The check needs no other extension, so it also
// runs against ICD builds that predate the surface and debug-utils work: it
// records behaviour the driver already had.
//
// Through the Khronos loader every submitted message reaches a callback twice,
// once from the loader's own callback list and once from the driver, because the
// loader registers the callback in both places. The expected count is exact, so
// a driver that registers or delivers nothing fails in either mode.
#pragma once
#include "vulkan_debug_alloc.hpp"

namespace debug_report_checks {

struct Received {
    unsigned calls = 0;
    VkDebugReportFlagsEXT flags = 0;
    VkDebugReportObjectTypeEXT type = VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT;
    uint64_t object = 0;
    size_t location = 0;
    int32_t code = 0;
    char prefix[32] = {}, message[64] = {};
};

inline VKAPI_ATTR VkBool32 VKAPI_CALL receive(VkDebugReportFlagsEXT flags,
    VkDebugReportObjectTypeEXT type, uint64_t object, size_t location, int32_t code,
    const char *prefix, const char *message, void *user)
{
    if (std::strcmp(prefix, "wsi-report")) return VK_FALSE; // driver and loader notices
    auto *received = static_cast<Received *>(user);
    ++received->calls;
    received->flags = flags;
    received->type = type;
    received->object = object;
    received->location = location;
    received->code = code;
    std::snprintf(received->prefix, sizeof(received->prefix), "%s", prefix);
    std::snprintf(received->message, sizeof(received->message), "%s", message);
    return VK_FALSE;
}

inline void check(PFN_vkGetInstanceProcAddr gipa, bool direct)
{
    wsi_checks::Allocator instance_blocks;
    wsi_checks::Allocator callback_blocks(instance_blocks.ledger);
    const char *extension = VK_EXT_DEBUG_REPORT_EXTENSION_NAME;
    VkInstance instance = VK_NULL_HANDLE;
    {
        WSI_INSTANCE_FN(vkCreateInstance);
        VkInstanceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &extension;
        WSI_CHECK(vkCreateInstance(&info, &instance_blocks.callbacks, &instance) == VK_SUCCESS);
    }
    WSI_INSTANCE_FN(vkCreateDebugReportCallbackEXT);
    WSI_INSTANCE_FN(vkDestroyDebugReportCallbackEXT);
    WSI_INSTANCE_FN(vkDebugReportMessageEXT);
    WSI_INSTANCE_FN(vkDestroyInstance);
    const unsigned per_message = direct ? 1 : 2;

    // errors accepts errors only; notices accepts warnings and information.
    Received errors, notices;
    const VkDebugReportCallbackCreateInfoEXT error_info{
        VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT, nullptr,
        VK_DEBUG_REPORT_ERROR_BIT_EXT, receive, &errors};
    const VkDebugReportCallbackCreateInfoEXT notice_info{
        VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT, nullptr,
        VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_INFORMATION_BIT_EXT, receive,
        &notices};
    const auto report = [&](VkDebugReportFlagsEXT flags, const char *message) {
        vkDebugReportMessageEXT(instance, flags, VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(instance)), 0x1234, -7,
            "wsi-report", message);
    };
    const auto payload = [&](const Received &received, VkDebugReportFlagsEXT flags,
                             const char *message) {
        return received.flags == flags &&
            received.type == VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT &&
            received.object == static_cast<uint64_t>(reinterpret_cast<uintptr_t>(instance)) &&
            received.location == 0x1234 && received.code == -7 &&
            !std::strcmp(received.prefix, "wsi-report") &&
            !std::strcmp(received.message, message);
    };

    VkDebugReportCallbackEXT notice_callback = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateDebugReportCallbackEXT(instance, &notice_info, nullptr,
        &notice_callback) == VK_SUCCESS && notice_callback);
    wsi_checks::check_object_allocations<VkDebugReportCallbackEXT>("debug-report callback",
        direct, instance_blocks, callback_blocks,
        [&](const VkAllocationCallbacks *allocator, VkDebugReportCallbackEXT *out) {
            return vkCreateDebugReportCallbackEXT(instance, &error_info, allocator, out);
        },
        [&](VkDebugReportCallbackEXT callback, const VkAllocationCallbacks *allocator) {
            vkDestroyDebugReportCallbackEXT(instance, callback, allocator);
        },
        [&] {
            const unsigned error_calls = errors.calls, notice_calls = notices.calls;
            report(VK_DEBUG_REPORT_ERROR_BIT_EXT, "an error");
            WSI_CHECK(errors.calls == error_calls + per_message &&
                notices.calls == notice_calls &&
                payload(errors, VK_DEBUG_REPORT_ERROR_BIT_EXT, "an error"));
            report(VK_DEBUG_REPORT_WARNING_BIT_EXT, "a warning");
            WSI_CHECK(errors.calls == error_calls + per_message &&
                notices.calls == notice_calls + per_message &&
                payload(notices, VK_DEBUG_REPORT_WARNING_BIT_EXT, "a warning"));
            report(VK_DEBUG_REPORT_DEBUG_BIT_EXT, "accepted by neither");
            WSI_CHECK(errors.calls == error_calls + per_message &&
                notices.calls == notice_calls + per_message);
        });
    std::printf("PASS vkCreateDebugReportCallbackEXT: two callbacks, each only its own flags\n");
    std::printf("PASS vkDebugReportMessageEXT: full payload, %u delivery(ies) per message\n",
        per_message);

    const unsigned error_calls = errors.calls;
    report(VK_DEBUG_REPORT_ERROR_BIT_EXT, "after destroy");
    WSI_CHECK(errors.calls == error_calls);
    const unsigned notice_calls = notices.calls;
    report(VK_DEBUG_REPORT_INFORMATION_BIT_EXT, "still registered");
    WSI_CHECK(notices.calls == notice_calls + per_message);
    vkDestroyDebugReportCallbackEXT(instance, VK_NULL_HANDLE, nullptr);
    vkDestroyDebugReportCallbackEXT(instance, notice_callback, nullptr);
    report(VK_DEBUG_REPORT_INFORMATION_BIT_EXT, "after both");
    WSI_CHECK(notices.calls == notice_calls + per_message && errors.calls == error_calls);
    std::puts("PASS vkDestroyDebugReportCallbackEXT: removes only that callback; null accepted");
    vkDestroyInstance(instance, &instance_blocks.callbacks);
    WSI_CHECK(!instance_blocks.live() && instance_blocks.ledger.blocks.empty());
    std::puts("PASS debug-report instance: every tracked block released");
}

} // namespace debug_report_checks
