// SPDX-License-Identifier: MIT
// Runs the surface, debug and unsupported-extension checks against the shipped
// ICD. "direct" loads the ICD itself; "loader" goes through a Vulkan loader
// (select the driver with VK_DRIVER_FILES or its registry entry).
// --instance-only is for hosts without a supported adapter. --only runs one
// check by itself: debug-report (needs nothing but VK_EXT_debug_report, so it
// also runs against older ICD builds), messenger, annotations or race.
#include "vulkan_debug_race_checks.hpp"
#include "vulkan_debug_report_checks.hpp"
#include "vulkan_unsupported_checks.hpp"

static void print_selected_driver()
{
    const HMODULE icd = GetModuleHandleA("osvgpu-vulkan-icd.dll");
    char path[MAX_PATH]{};
    WSI_CHECK(icd && GetModuleFileNameA(icd, path, sizeof(path)));
    std::printf("loader selected ICD %s\n", path);
}

static VkPhysicalDevice adapter(PFN_vkGetInstanceProcAddr gipa, VkInstance instance)
{
    WSI_INSTANCE_FN(vkEnumeratePhysicalDevices);
    WSI_INSTANCE_FN(vkGetPhysicalDeviceProperties);
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    WSI_CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS &&
        count == 1);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    std::printf("device %04x:%04x %s\n", properties.vendorID, properties.deviceID,
        properties.deviceName);
    WSI_CHECK(properties.vendorID == 0x10de);
    return physical;
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // A crash must end an unattended run, not wait in an error dialog.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const bool direct = argc >= 3 && !std::strcmp(argv[1], "direct");
    const bool instance_only = argc == 4 && !std::strcmp(argv[3], "--instance-only");
    const char *only = argc == 5 && !std::strcmp(argv[3], "--only") ? argv[4] : nullptr;
    const auto selected = [only](const char *name) { return only && !std::strcmp(only, name); };
    const bool device_only = selected("annotations") || selected("race");
    if (argc < 3 || (!direct && std::strcmp(argv[1], "loader")) ||
        (argc > 3 && !instance_only && !device_only && !selected("debug-report") &&
            !selected("messenger"))) {
        std::puts("usage: test_vulkan_wsi_debug direct|loader <dll> "
            "[--instance-only | --only debug-report|messenger|annotations|race]");
        return 2;
    }
    const HMODULE module = LoadLibraryA(argv[2]);
    WSI_CHECK(module);
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void *>(
        GetProcAddress(module, direct ? "vk_icdGetInstanceProcAddr" : "vkGetInstanceProcAddr")));
    WSI_CHECK(gipa);
    const auto physical_proc = direct ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(module, "vk_icdGetPhysicalDeviceProcAddr")))
        : nullptr;
    WSI_CHECK(!direct || physical_proc);
    std::printf("mode=%s\n", argv[1]);

    if (selected("debug-report") || selected("messenger")) {
        // A plain instance keeps the loader's driver loaded long enough to name it.
        const VkInstance null_instance = VK_NULL_HANDLE;
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(
            gipa(null_instance, "vkCreateInstance"));
        WSI_CHECK(create);
        VkInstanceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        VkInstance instance = VK_NULL_HANDLE;
        WSI_CHECK(create(&info, nullptr, &instance) == VK_SUCCESS);
        if (!direct) print_selected_driver();
        if (selected("messenger")) wsi_checks::check_messenger(gipa, direct);
        else debug_report_checks::check(gipa, direct);
        WSI_INSTANCE_FN(vkDestroyInstance);
        vkDestroyInstance(instance, nullptr);
        std::printf("RESULT: PASS (%s only)\n", only);
        return 0;
    }

    if (!only) wsi_checks::check_advertised(gipa);
    wsi_checks::Messages lifecycle;
    const VkInstance instance = wsi_checks::create_instance(gipa, lifecycle);
    if (!direct) print_selected_driver();
    if (!only) {
        debug_report_checks::check(gipa, direct);
        wsi_checks::check_messenger(gipa, direct);
        unsupported_checks::check_instance(gipa, instance, physical_proc);
    }
    if (!instance_only) {
        const VkPhysicalDevice physical = adapter(gipa, instance);
        if (!only) wsi_checks::check_surface(gipa, instance, physical, direct);
        if (!only || selected("annotations"))
            wsi_checks::check_device_annotations(gipa, instance, physical, true);
        if (!only || selected("race"))
            debug_race_checks::check(gipa, instance, physical);
        if (!only) unsupported_checks::check_device(gipa, instance, physical);
    }
    wsi_checks::destroy_instance(gipa, instance, lifecycle);
    std::printf("RESULT: PASS%s\n", instance_only ? " (instance checks only)" : "");
    return 0;
}
