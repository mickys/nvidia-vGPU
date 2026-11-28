// SPDX-License-Identifier: MIT
// VK_EXT_host_query_reset on the query pools of events_queries.inc. It is
// offered where those pools exist: on a graphics-capable adapter. Included by
// osvgpu_vulkan_icd.cpp after events_queries.inc.
//
// The core 1.2 name vkResetQueryPool is not resolved: the device reports
// Vulkan 1.0.

// A host command: it records nothing and has taken effect when it returns. The
// queries become unavailable, whatever their state was (a new pool's queries
// included). VkQueryPool is not externally synchronized: other threads may
// reset or read other queries of the pool, and queue submissions may execute
// query commands on them, all under sync_lock. A reset makes nothing available,
// so no result waiter has to be woken.
static VKAPI_ATTR void VKAPI_CALL reset_query_pool_host(VkDevice device,
    VkQueryPool handle, uint32_t first, uint32_t count)
{
    if (!device || !handle) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkQueryPool pool = find_query_pool(device, handle);
    // A foreign pool or a range outside the pool is invalid usage: nothing is
    // changed.
    if (pool && query_range(pool, first, count))
        for (uint32_t i = 0; i < count; ++i)
            pool->slots[first + i] = {0, osvgpu_query_state::reset};
    ReleaseSRWLockExclusive(&device->sync_lock);
}

// hostQueryReset is mandatory for the extension. An adapter without the
// extension leaves the structure untouched, like any structure it does not know.
static void report_host_query_reset_features(VkPhysicalDevice physical, void *next)
{
    for (auto *chain = static_cast<VkBaseOutStructure *>(next); chain;
         chain = chain->pNext)
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES &&
            physical_graphics_enabled(physical))
            reinterpret_cast<VkPhysicalDeviceHostQueryResetFeatures *>(chain)->
                hostQueryReset = VK_TRUE;
}

static PFN_vkVoidFunction host_query_reset_device_proc(VkDevice device,
    const char *name)
{
    return device->host_query_reset_enabled &&
        !std::strcmp(name, "vkResetQueryPoolEXT") ?
        reinterpret_cast<PFN_vkVoidFunction>(reset_query_pool_host) : nullptr;
}

// vkGetInstanceProcAddr resolves a device extension command when some adapter
// of the instance offers the extension, which it does only if the instance
// enabled what the extension depends on.
static PFN_vkVoidFunction host_query_reset_instance_proc(VkInstance instance,
    const char *name)
{
    if (std::strcmp(name, "vkResetQueryPoolEXT") ||
        !device_extension_dependencies_met(instance, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME))
        return nullptr;
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    discovery_lock_guard guard(instance->discovery_lock);
    if (discover_instance_adapters(instance) == VK_SUCCESS)
        for (uint32_t i = 0; i < instance->physical_count; ++i) {
            auto *physical = instance->physical_devices[i];
            if (physical->seen_generation == instance->adapter_generation &&
                physical_graphics_enabled(physical))
                return reinterpret_cast<PFN_vkVoidFunction>(reset_query_pool_host);
        }
#else
    (void)instance;
#endif
    return nullptr;
}
