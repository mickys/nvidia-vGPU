// SPDX-License-Identifier: MIT
// VK_EXT_calibrated_timestamps and VK_KHR_calibrated_timestamps. Included by
// osvgpu_vulkan_icd.cpp after vulkan/events_queries.inc.
//
// The two time domains are the device timer that vkCmdWriteTimestamp writes
// (vulkan/timestamp_query.inc) and the Windows performance counter. A device
// sample is a timestamp packet of its own, outside any queue submission: the
// per-context packet lock lets it run between the packets of a submission that
// another thread is executing. It is bracketed by two reads of the host
// counter. Of a few attempts the one with the shortest bracket is reported,
// with the counter value in the middle of the bracket. The reported maximum
// deviation is the whole bracket, rounded up, plus one step of the device
// timer, so it holds wherever in the bracket the device sample was taken.

static constexpr uint32_t osvgpu_calibration_attempts = 5;
// The step of the GPU's nanosecond timer, which advances in units of 32 ns.
static constexpr uint64_t osvgpu_device_timer_step_ns = 32;

static bool physical_calibrated_timestamps_supported(VkPhysicalDevice physical)
{
    return physical && physical->instance && physical_timestamps_enabled(physical);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_calibrateable_time_domains(
    VkPhysicalDevice physical, uint32_t *count, VkTimeDomainEXT *domains)
{
    if (!physical || !count) return VK_ERROR_INITIALIZATION_FAILED;
    const VkTimeDomainEXT supported[] = {VK_TIME_DOMAIN_DEVICE_EXT,
        VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT};
    constexpr uint32_t available = 2;
    if (!domains) {
        *count = available;
        return VK_SUCCESS;
    }
    const uint32_t written = *count < available ? *count : available;
    for (uint32_t i = 0; i < written; ++i) domains[i] = supported[i];
    *count = written;
    return written < available ? VK_INCOMPLETE : VK_SUCCESS;
}

static uint64_t host_ticks_to_ns_rounded_up(uint64_t ticks, uint64_t frequency)
{
    const unsigned __int128 scaled =
        static_cast<unsigned __int128>(ticks) * 1000000000u + (frequency - 1);
    return static_cast<uint64_t>(scaled / frequency);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_calibrated_timestamps(VkDevice device,
    uint32_t count, const VkCalibratedTimestampInfoEXT *infos, uint64_t *timestamps,
    uint64_t *max_deviation)
{
    if (!device || !count || !infos || !timestamps || !max_deviation ||
        !device->calibration_report)
        return VK_ERROR_INITIALIZATION_FAILED;
    bool wants_device = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (infos[i].sType != VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT)
            return VK_ERROR_INITIALIZATION_FAILED;
        if (infos[i].timeDomain == VK_TIME_DOMAIN_DEVICE_EXT) wants_device = true;
        else if (infos[i].timeDomain != VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT)
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    AcquireSRWLockShared(&device->sync_lock);
    const bool lost = device->lost;
    ReleaseSRWLockShared(&device->sync_lock);
    if (lost) return VK_ERROR_DEVICE_LOST;

    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        return VK_ERROR_UNKNOWN;
    uint64_t best_window = UINT64_MAX, best_before = 0, best_device = 0;
    NTSTATUS status = STATUS_SUCCESS;
    // One report page: one calibration at a time.
    AcquireSRWLockExclusive(&device->calibration_lock);
    const uint32_t attempts = wants_device ? osvgpu_calibration_attempts : 1;
    for (uint32_t attempt = 0; attempt < attempts && status == STATUS_SUCCESS;
            ++attempt) {
        LARGE_INTEGER before{}, after{};
        uint64_t device_time = 0;
        QueryPerformanceCounter(&before);
        if (wants_device)
            status = osvgpu_submit_wddm_timestamp(device->transfer->backend,
                transfer_calls(), device->calibration_report->allocation,
                device->calibration_report->backing, next_timestamp_marker(),
                &device_time);
        QueryPerformanceCounter(&after);
        const uint64_t window =
            static_cast<uint64_t>(after.QuadPart - before.QuadPart);
        if (status == STATUS_SUCCESS && window < best_window) {
            best_window = window;
            best_before = static_cast<uint64_t>(before.QuadPart);
            best_device = device_time;
        }
    }
    ReleaseSRWLockExclusive(&device->calibration_lock);
    if (status != STATUS_SUCCESS) {
        // A packet that fails or times out leaves the GPU's state unknown.
        AcquireSRWLockExclusive(&device->sync_lock);
        device->lost = true;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
    const uint64_t host_time = best_before + best_window / 2;
    for (uint32_t i = 0; i < count; ++i)
        timestamps[i] = infos[i].timeDomain == VK_TIME_DOMAIN_DEVICE_EXT ?
            best_device : host_time;
    *max_deviation = host_ticks_to_ns_rounded_up(best_window,
        static_cast<uint64_t>(frequency.QuadPart)) + osvgpu_device_timer_step_ns;
    return VK_SUCCESS;
}

// The device commands of one of the two extensions.
static PFN_vkVoidFunction calibrated_timestamps_command(const char *name, bool ext,
    bool khr)
{
    if (ext && !std::strcmp(name, "vkGetCalibratedTimestampsEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_calibrated_timestamps);
    if (khr && !std::strcmp(name, "vkGetCalibratedTimestampsKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_calibrated_timestamps);
    return nullptr;
}

// Whether some physical device of the instance offers the extensions. The
// loader looks the commands up before it enumerates physical devices, so this
// discovers the adapters itself, as vulkan/transfer2.inc does.
static bool instance_offers_calibrated_timestamps(VkInstance instance)
{
    if (!instance || !instance->properties2_enabled) return false;
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    discovery_lock_guard guard(instance->discovery_lock);
    if (discover_instance_adapters(instance) == VK_SUCCESS)
        for (uint32_t i = 0; i < instance->physical_count; ++i) {
            auto *physical = instance->physical_devices[i];
            if (physical->seen_generation == instance->adapter_generation &&
                physical_calibrated_timestamps_supported(physical)) return true;
        }
#endif
    return false;
}

static PFN_vkVoidFunction calibrated_timestamps_physical_proc(VkInstance instance,
    const char *name)
{
    if (std::strcmp(name, "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT") &&
        std::strcmp(name, "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR"))
        return nullptr;
    return instance_offers_calibrated_timestamps(instance) ?
        reinterpret_cast<PFN_vkVoidFunction>(get_calibrateable_time_domains) : nullptr;
}

static PFN_vkVoidFunction calibrated_timestamps_instance_proc(VkInstance instance,
    const char *name)
{
    const PFN_vkVoidFunction command = calibrated_timestamps_command(name, true, true);
    return command && instance_offers_calibrated_timestamps(instance) ? command : nullptr;
}
