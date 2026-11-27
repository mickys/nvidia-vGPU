// SPDX-License-Identifier: MIT
// Public dispatch for VK_EXT_debug_utils. Device-level commands resolve through
// both vkGetDeviceProcAddr and vkGetInstanceProcAddr once the instance enables
// the extension.
#define DEBUG_UTILS_PROC(vk_name, function) \
    if (std::strcmp(name, #vk_name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(function)

#ifdef _WIN32
static PFN_vkVoidFunction debug_utils_device_command(const char *name)
{
    DEBUG_UTILS_PROC(vkSetDebugUtilsObjectNameEXT, set_debug_utils_object_name);
    DEBUG_UTILS_PROC(vkSetDebugUtilsObjectTagEXT, set_debug_utils_object_tag);
    DEBUG_UTILS_PROC(vkQueueBeginDebugUtilsLabelEXT, vkQueueBeginDebugUtilsLabelEXT);
    DEBUG_UTILS_PROC(vkQueueEndDebugUtilsLabelEXT, vkQueueEndDebugUtilsLabelEXT);
    DEBUG_UTILS_PROC(vkQueueInsertDebugUtilsLabelEXT, vkQueueInsertDebugUtilsLabelEXT);
    DEBUG_UTILS_PROC(vkCmdBeginDebugUtilsLabelEXT, vkCmdBeginDebugUtilsLabelEXT);
    DEBUG_UTILS_PROC(vkCmdEndDebugUtilsLabelEXT, vkCmdEndDebugUtilsLabelEXT);
    DEBUG_UTILS_PROC(vkCmdInsertDebugUtilsLabelEXT, vkCmdInsertDebugUtilsLabelEXT);
    return nullptr;
}
#endif

static PFN_vkVoidFunction debug_utils_instance_proc(VkInstance instance, const char *name)
{
#ifdef _WIN32
    if (!instance->debug_utils_enabled) return nullptr;
    DEBUG_UTILS_PROC(vkCreateDebugUtilsMessengerEXT, vkCreateDebugUtilsMessengerEXT);
    DEBUG_UTILS_PROC(vkDestroyDebugUtilsMessengerEXT, vkDestroyDebugUtilsMessengerEXT);
    DEBUG_UTILS_PROC(vkSubmitDebugUtilsMessageEXT, vkSubmitDebugUtilsMessageEXT);
    return debug_utils_device_command(name);
#else
    (void)instance; (void)name;
    return nullptr;
#endif
}
#undef DEBUG_UTILS_PROC
