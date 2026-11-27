// SPDX-License-Identifier: MIT
// Offline replay of the surface, debug and unsupported-extension checks on the
// mocked WDDM adapter. The mock does not execute the labelled copy.
#include "vulkan_debug_race_checks.hpp"
#include "vulkan_debug_report_checks.hpp"
#include "vulkan_unsupported_checks.hpp"

static void test_wsi_debug_public(PFN_vkGetInstanceProcAddr gipa,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *),
    PFN_GetPhysicalDeviceProcAddr physical_proc)
{
    wsi_checks::check_advertised(gipa);
    debug_report_checks::check(gipa, true);
    wsi_checks::check_messenger(gipa, true);
    wsi_checks::Messages lifecycle;
    const VkInstance instance = wsi_checks::create_instance(gipa, lifecycle);
    set_backend(instance, &fixture_discovery_backend);
    const auto adapter_devices = reinterpret_cast<enumerate_luid_fn>(
        gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    assert(adapter_devices && adapter_devices(instance, luid, &count, &physical) == VK_SUCCESS &&
        count == 1);
    wsi_checks::check_surface(gipa, instance, physical, true);
    wsi_checks::check_device_annotations(gipa, instance, physical, false);
    debug_race_checks::check(gipa, instance, physical);
    unsupported_checks::check_instance(gipa, instance, physical_proc);
    unsupported_checks::check_device(gipa, instance, physical);
    wsi_checks::destroy_instance(gipa, instance, lifecycle);
    std::puts("PASS public WSI/debug/unsupported-extension replay");
}
