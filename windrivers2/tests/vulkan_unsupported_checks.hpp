// SPDX-License-Identifier: MIT
// Proves that extensions the ICD does not support stay out of reach: not
// advertised, rejected at instance or device creation, and no command of theirs
// resolves.
//
// Creation requires every dependency of an enabled extension to be enabled too
// (VUID-vkCreateInstance-ppEnabledExtensionNames-01388,
// VUID-vkCreateDevice-ppEnabledExtensionNames-01387), so each rejection is
// requested with the extension's dependency closure:
//  - every dependency supported: the dependencies alone are accepted and adding
//    the extension is rejected, so the rejection is the extension's;
//  - some dependency unsupported too: the whole set is rejected, which cannot
//    single out the extension;
//  - no valid request exists at all (a core version above the device's 1.0, or
//    a device extension needing an unsupported instance extension): no creation
//    result is claimed; enumeration and command lookup are the evidence.
//
// A loader returns trampolines from vkGetInstanceProcAddr for every command it
// knows, so instance and physical-device lookups are only checked against the
// driver itself (get_physical_proc non-null).
#pragma once
#include "vulkan_wsi_debug_checks.hpp"

#include <set>
#include <string>
#include <vector>

namespace unsupported_checks {

struct Row {
    const char *command, *extension, *second_extension;
    bool instance_extension;
};

struct Dependency {
    const char *name;
    bool instance_extension;
};

struct Extension {
    const char *name;
    bool instance_extension, needs_newer_core;
    Dependency dependencies[12];
};

static const Row rows[] = {
#define OSVGPU_UNSUPPORTED_COMMANDS
#include "vulkan_unsupported_commands.inc"
#undef OSVGPU_UNSUPPORTED_COMMANDS
};

static const Extension extensions[] = {
#define OSVGPU_UNSUPPORTED_EXTENSIONS
#include "vulkan_unsupported_commands.inc"
#undef OSVGPU_UNSUPPORTED_EXTENSIONS
};

inline void print_by_extension(const char *what)
{
    std::set<std::string> seen;
    for (const Row &row : rows) {
        if (!seen.insert(row.extension).second) continue;
        unsigned commands = 0;
        for (const Row &other : rows) commands += !std::strcmp(other.extension, row.extension);
        std::printf("PASS unsupported %s (%s): %u command(s) %s\n", row.extension,
            row.instance_extension ? "instance" : "device", commands, what);
    }
}

inline std::set<std::string> names_of(const std::vector<VkExtensionProperties> &properties)
{
    std::set<std::string> names;
    for (const auto &property : properties) names.insert(property.extensionName);
    return names;
}

inline std::set<std::string> instance_extension_names(PFN_vkGetInstanceProcAddr gipa)
{
    const VkInstance instance = VK_NULL_HANDLE;
    WSI_INSTANCE_FN(vkEnumerateInstanceExtensionProperties);
    uint32_t count = 0;
    WSI_CHECK(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> properties(count);
    WSI_CHECK(vkEnumerateInstanceExtensionProperties(nullptr, &count, properties.data()) ==
        VK_SUCCESS);
    return names_of(properties);
}

struct Tally {
    unsigned attributable = 0, whole_set = 0, no_valid_request = 0;
};

inline void check_instance(PFN_vkGetInstanceProcAddr gipa, VkInstance enabled_instance,
    PFN_vkGetInstanceProcAddr get_physical_proc)
{
    const auto advertised = instance_extension_names(gipa);
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    WSI_CHECK(create_instance);
    const auto create = [&](const std::vector<const char *> &names, VkInstance *out) {
        VkInstanceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.enabledExtensionCount = static_cast<uint32_t>(names.size());
        info.ppEnabledExtensionNames = names.data();
        return create_instance(&info, nullptr, out);
    };
    Tally tally;
    for (const Extension &extension : extensions) {
        if (!extension.instance_extension) continue;
        WSI_CHECK(!advertised.count(extension.name));
        WSI_CHECK(!extension.needs_newer_core);
        std::vector<const char *> supported, request;
        std::string missing;
        for (const Dependency &dependency : extension.dependencies) {
            if (!dependency.name) break;
            WSI_CHECK(dependency.instance_extension);
            request.push_back(dependency.name);
            if (advertised.count(dependency.name)) supported.push_back(dependency.name);
            else missing += std::string(" ") + dependency.name;
        }
        VkInstance control = VK_NULL_HANDLE;
        WSI_CHECK(create(supported, &control) == VK_SUCCESS && control);
        const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
            gipa(control, "vkDestroyInstance"));
        WSI_CHECK(destroy);
        destroy(control, nullptr);
        request.push_back(extension.name);
        VkInstance rejected = VK_NULL_HANDLE;
        WSI_CHECK(create(request, &rejected) == VK_ERROR_EXTENSION_NOT_PRESENT);
        if (missing.empty()) {
            ++tally.attributable;
            std::printf("instance extension %s: %u dependencies accepted alone, rejected "
                "with it added\n", extension.name, static_cast<unsigned>(supported.size()));
        } else {
            ++tally.whole_set;
            std::printf("instance extension %s: set rejected; also unsupported:%s\n",
                extension.name, missing.c_str());
        }
    }
    std::printf("instance creation rejections: attributable=%u whole-set=%u\n",
        tally.attributable, tally.whole_set);
    WSI_CHECK(tally.attributable >= 1);
    if (!get_physical_proc) {
        std::puts("loader mode: instance-level lookups are the loader's, not checked");
        return;
    }
    for (const Row &row : rows) {
        WSI_CHECK(!gipa(VK_NULL_HANDLE, row.command));
        WSI_CHECK(!gipa(enabled_instance, row.command));
        WSI_CHECK(!get_physical_proc(enabled_instance, row.command));
    }
    print_by_extension("unresolved through vkGetInstanceProcAddr and the physical-device lookup");
}

// instance must have wsi_checks::instance_extensions enabled: every supported
// instance extension that a row depends on has to be among them.
inline void check_device(PFN_vkGetInstanceProcAddr gipa, VkInstance instance,
    VkPhysicalDevice physical)
{
    WSI_INSTANCE_FN(vkEnumerateDeviceExtensionProperties);
    WSI_INSTANCE_FN(vkCreateDevice);
    WSI_INSTANCE_FN(vkGetDeviceProcAddr);
    const auto instance_advertised = instance_extension_names(gipa);
    std::set<std::string> enabled;
    for (const char *name : wsi_checks::instance_extensions) enabled.insert(name);
    uint32_t count = 0;
    WSI_CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) ==
        VK_SUCCESS);
    std::vector<VkExtensionProperties> properties(count);
    WSI_CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count,
        properties.data()) == VK_SUCCESS);
    const auto advertised_names = names_of(properties);
    std::vector<const char *> advertised;
    for (const auto &property : properties) {
        advertised.push_back(property.extensionName);
        std::printf("device advertises %s\n", property.extensionName);
    }
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        nullptr, 0, 0, 1, &priority};
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    const auto create = [&](const std::vector<const char *> &names, VkDevice *out) {
        info.enabledExtensionCount = static_cast<uint32_t>(names.size());
        info.ppEnabledExtensionNames = names.data();
        return vkCreateDevice(physical, &info, nullptr, out);
    };
    const PFN_vkGetDeviceProcAddr gdpa = vkGetDeviceProcAddr;
    const auto destroy_device = [&](VkDevice device) {
        WSI_DEVICE_FN(vkDestroyDevice);
        vkDestroyDevice(device, nullptr);
    };
    Tally tally;
    unsigned total = 0;
    for (const Extension &extension : extensions) {
        if (extension.instance_extension) continue;
        ++total;
        WSI_CHECK(!advertised_names.count(extension.name));
        std::vector<const char *> supported, request;
        std::string missing, missing_instance;
        for (const Dependency &dependency : extension.dependencies) {
            if (!dependency.name) break;
            if (dependency.instance_extension) {
                if (!instance_advertised.count(dependency.name))
                    missing_instance += std::string(" ") + dependency.name;
                else WSI_CHECK(enabled.count(dependency.name));
                continue;
            }
            request.push_back(dependency.name);
            if (advertised_names.count(dependency.name)) supported.push_back(dependency.name);
            else missing += std::string(" ") + dependency.name;
        }
        if (extension.needs_newer_core || !missing_instance.empty()) {
            ++tally.no_valid_request;
            std::printf("device extension %s: no valid creation request (%s%s), no creation "
                "result claimed\n", extension.name,
                extension.needs_newer_core ? "needs a core version above 1.0"
                                           : "unsupported instance dependency:",
                extension.needs_newer_core ? "" : missing_instance.c_str());
            continue;
        }
        VkDevice control = VK_NULL_HANDLE;
        WSI_CHECK(create(supported, &control) == VK_SUCCESS && control);
        destroy_device(control);
        request.push_back(extension.name);
        VkDevice rejected = VK_NULL_HANDLE;
        WSI_CHECK(create(request, &rejected) == VK_ERROR_EXTENSION_NOT_PRESENT);
        if (missing.empty()) {
            ++tally.attributable;
            std::printf("device extension %s: dependencies accepted alone, rejected with it "
                "added\n", extension.name);
        } else {
            ++tally.whole_set;
            std::printf("device extension %s: set rejected; also unsupported:%s\n",
                extension.name, missing.c_str());
        }
    }
    std::printf("device creation rejections: attributable=%u whole-set=%u "
        "no-valid-request=%u of %u extensions\n", tally.attributable, tally.whole_set,
        tally.no_valid_request, total);
    WSI_CHECK(tally.attributable >= 1 &&
        tally.attributable + tally.whole_set + tally.no_valid_request == total);

    // With everything the device does offer enabled, still nothing resolves.
    VkDevice device = VK_NULL_HANDLE;
    WSI_CHECK(create(advertised, &device) == VK_SUCCESS && device);
    unsigned resolved = 0;
    for (const Row &row : rows)
        if (gdpa(device, row.command)) {
            std::printf("RESOLVED %s (%s)\n", row.command, row.extension);
            ++resolved;
        }
    WSI_CHECK(!resolved);
    destroy_device(device);
    print_by_extension("unresolved through vkGetDeviceProcAddr");
    std::printf("PASS unsupported device lookup: %u commands\n",
        static_cast<unsigned>(sizeof(rows) / sizeof(rows[0])));
}

} // namespace unsupported_checks
