// SPDX-License-Identifier: MIT
// The catalog mode uses the same 1.0 device-creation and dispatch helpers as
// the existing unsupported sweep. One TSV record is emitted for every input row.
struct CatalogDependencies {
    std::vector<const char *> instance, device;
};

struct CatalogExtension {
    const char *name, *kind;
    std::vector<const char *> commands;
    std::vector<CatalogDependencies> choices;
};

struct CatalogField {
    const char *name, *kind;
    std::vector<const char *> providers;
    bool core10;
};

#include "vulkan_catalog_sweep.inc"

static bool catalog_kind(const char *actual, const char *expected)
{
    return !std::strcmp(actual, expected);
}

static void catalog_row(const Path &path, const char *name, const char *status,
    const char *detail)
{
    std::printf("CAT\t%s\t%s\t%s\t%s\n", path.label, name, status, detail);
}

static bool catalog_contains(const std::vector<const char *> &names, const char *name)
{
    for (const char *entry : names)
        if (!std::strcmp(entry, name)) return true;
    return false;
}

static std::vector<VkExtensionProperties> catalog_instance_extensions(const Path &path)
{
    const auto enumerate = lookup<PFN_vkEnumerateInstanceExtensionProperties>(path.gipa,
        VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    CHECK(enumerate);
    uint32_t count = 0;
    CHECK(enumerate(nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> result(count);
    CHECK(enumerate(nullptr, &count, result.data()) == VK_SUCCESS);
    result.resize(count);
    return result;
}

static Driver catalog_driver(const Path &path, const std::vector<const char *> &enabled)
{
    Driver driver{&path};
    CHECK(create_instance(path, enabled, &driver.instance) == VK_SUCCESS);
    const auto enumerate = lookup<PFN_vkEnumeratePhysicalDevices>(path.gipa, driver.instance,
        "vkEnumeratePhysicalDevices");
    const auto properties = lookup<PFN_vkGetPhysicalDeviceProperties>(path.gipa, driver.instance,
        "vkGetPhysicalDeviceProperties");
    const auto queues = lookup<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(path.gipa,
        driver.instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    driver.create_device = lookup<PFN_vkCreateDevice>(path.gipa, driver.instance, "vkCreateDevice");
    driver.gdpa = lookup<PFN_vkGetDeviceProcAddr>(path.gipa, driver.instance, "vkGetDeviceProcAddr");
    CHECK(enumerate && properties && queues && driver.create_device && driver.gdpa);
    uint32_t count = 0;
    CHECK(enumerate(driver.instance, &count, nullptr) == VK_SUCCESS && count == 1);
    CHECK(enumerate(driver.instance, &count, &driver.physical) == VK_SUCCESS && count == 1);
    VkPhysicalDeviceProperties props{};
    properties(driver.physical, &props);
    CHECK(props.vendorID == 0x10de && props.deviceID == 0x26b1);
    CHECK(VK_API_VERSION_MAJOR(props.apiVersion) == 1 && VK_API_VERSION_MINOR(props.apiVersion) == 0);
    count = 0;
    queues(driver.physical, &count, nullptr);
    CHECK(count > 0);
    std::vector<VkQueueFamilyProperties> families(count);
    queues(driver.physical, &count, families.data());
    CHECK(count > 0 && families[0].queueCount > 0);
    std::printf("CAT_DEVICE\t%s\t%s\t%08x\t%08x\n", path.label, props.deviceName,
        props.apiVersion, families[0].queueFlags);
    return driver;
}

static std::vector<VkExtensionProperties> catalog_device_extensions(const Driver &driver)
{
    const auto enumerate = lookup<PFN_vkEnumerateDeviceExtensionProperties>(driver.path->gipa,
        driver.instance, "vkEnumerateDeviceExtensionProperties");
    CHECK(enumerate);
    uint32_t count = 0;
    CHECK(enumerate(driver.physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> result(count);
    CHECK(enumerate(driver.physical, nullptr, &count, result.data()) == VK_SUCCESS);
    result.resize(count);
    return result;
}

static void catalog_destroy_instance(const Driver &driver)
{
    const auto destroy = lookup<PFN_vkDestroyInstance>(driver.path->gipa, driver.instance,
        "vkDestroyInstance");
    CHECK(destroy);
    destroy(driver.instance, nullptr);
}

static const CatalogDependencies *catalog_choose(const CatalogExtension &extension,
    const std::vector<VkExtensionProperties> &instance_list,
    const std::vector<VkExtensionProperties> &device_list)
{
    const CatalogDependencies *best = nullptr;
    size_t best_missing = SIZE_MAX;
    for (const auto &choice : extension.choices) {
        bool valid = true;
        for (const char *name : choice.instance) valid &= listed(instance_list, name);
        if (catalog_kind(extension.kind, "instance") && !choice.device.empty()) valid = false;
        if (!valid) continue;
        size_t missing = 0;
        for (const char *name : choice.device) missing += !listed(device_list, name);
        if (!best || missing < best_missing ||
            (missing == best_missing && choice.instance.size() + choice.device.size() <
                best->instance.size() + best->device.size())) {
            best = &choice;
            best_missing = missing;
        }
    }
    return best;
}

static bool catalog_refusal(const Path &path, const Driver &baseline,
    const std::vector<const char *> &enabled, const CatalogExtension &extension,
    const CatalogDependencies &choice, bool instance,
    const std::vector<VkExtensionProperties> &device_list, const char **method)
{
    std::vector<const char *> instance_enabled = enabled;
    for (const char *name : choice.instance)
        if (!catalog_contains(instance_enabled, name)) instance_enabled.push_back(name);
    if (instance) {
        const Driver control = catalog_driver(path, instance_enabled);
        catalog_destroy_instance(control);
        instance_enabled.push_back(extension.name);
        VkInstance unexpected = VK_NULL_HANDLE;
        const VkResult result = create_instance(path, instance_enabled, &unexpected);
        if (result == VK_SUCCESS)
            catalog_destroy_instance(Driver{&path, unexpected});
        *method = "instance-isolated";
        std::printf("CAT_REFUSAL\t%s\t%s\t%d\t%s\t%s\n", path.label, extension.name,
            result, *method, joined(instance_enabled).c_str());
        return result == VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    const bool extra_instance = instance_enabled.size() != enabled.size();
    const Driver selected = extra_instance ? catalog_driver(path, instance_enabled) : baseline;
    const auto advertised = extra_instance ? catalog_device_extensions(selected) : device_list;
    std::vector<const char *> control, request;
    for (const char *name : choice.device)
        if (listed(advertised, name)) control.push_back(name);
    VkDevice device = VK_NULL_HANDLE;
    // Only an isolated refusal has a dependency-complete positive control.
    // For a missing closure, the plain device (created above) is the control.
    const bool isolated = control.size() == choice.device.size();
    if (isolated) {
        CHECK(create_device(selected, control, &device) == VK_SUCCESS && device);
        destroy_device(selected, device);
    }
    request.push_back(extension.name);
    request.insert(request.end(), choice.device.begin(), choice.device.end());
    const VkResult result = create_device(selected, request, &device);
    if (result == VK_SUCCESS) destroy_device(selected, device);
    if (extra_instance) catalog_destroy_instance(selected);
    *method = isolated ? "device-isolated" : "device-closure";
    std::printf("CAT_REFUSAL\t%s\t%s\t%d\t%s\t%s\n", path.label, extension.name, result,
        *method, joined(request).c_str());
    return result == VK_ERROR_EXTENSION_NOT_PRESENT;
}

static void run_catalog_path(const Path &path)
{
    const auto instance_list = catalog_instance_extensions(path);
    const char *properties2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    CHECK(listed(instance_list, properties2));
    const std::vector<const char *> enabled{properties2};
    const Driver driver = catalog_driver(path, enabled);
    const auto device_list = catalog_device_extensions(driver);
    for (const auto &entry : instance_list)
        std::printf("CAT_ADVERTISED\t%s\tinstance\t%s\n", path.label, entry.extensionName);
    for (const auto &entry : device_list)
        std::printf("CAT_ADVERTISED\t%s\tdevice\t%s\n", path.label, entry.extensionName);

    // A valid 1.0 positive control. Absent-extension structures require a
    // runtime provider of their own before joining this chain.
    const auto features2 = lookup<PFN_vkGetPhysicalDeviceFeatures2KHR>(path.gipa, driver.instance,
        "vkGetPhysicalDeviceFeatures2KHR");
    const auto features = lookup<PFN_vkGetPhysicalDeviceFeatures>(path.gipa, driver.instance,
        "vkGetPhysicalDeviceFeatures");
    CHECK(features && features2);
    VkPhysicalDeviceFeatures legacy{};
    VkPhysicalDeviceFeatures2KHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR};
    features(driver.physical, &legacy);
    features2(driver.physical, &query);
    CHECK(!std::memcmp(&legacy, &query.features, sizeof(legacy)));
    VkDevice plain = VK_NULL_HANDLE;
    CHECK(create_device(driver, {}, &plain) == VK_SUCCESS && plain);
    CHECK(driver.gdpa(plain, "vkCmdCopyBuffer"));

    for (const auto &extension : catalog_extensions) {
        const bool instance = catalog_kind(extension.kind, "instance");
        if (!instance && !catalog_kind(extension.kind, "device")) {
            catalog_row(path, extension.name, extension.kind, "-");
            continue;
        }
        if (listed(instance_list, extension.name) || listed(device_list, extension.name)) {
            catalog_row(path, extension.name, "owner", extension.kind);
            continue;
        }
        bool null_commands = true;
        for (const char *command : extension.commands) {
            const bool is_null = !driver.gdpa(plain, command);
            null_commands &= is_null;
            std::printf("CAT_GDPA\t%s\t%s\t%s\t%s\n", path.label, extension.name, command,
                is_null ? "NULL" : "NON_NULL");
        }
        if (!null_commands) {
            catalog_row(path, extension.name, "review", "non-null-command");
            continue;
        }
        const auto *choice = catalog_choose(extension, instance_list, device_list);
        if (!choice) {
            catalog_row(path, extension.name, "no-valid-refusal",
                extension.choices.empty() ? "requires-newer-core" : "missing-instance-dependency");
            continue;
        }
        const char *method = nullptr;
        const bool rejected = catalog_refusal(path, driver, enabled, extension, *choice, instance,
            device_list, &method);
        catalog_row(path, extension.name, rejected ? "absence-pass" : "review", method);
    }
    destroy_device(driver, plain);
    for (const auto &field : catalog_fields) {
        std::vector<const char *> advertised;
        for (const char *provider : field.providers)
            if (listed(device_list, provider) || listed(instance_list, provider))
                advertised.push_back(provider);
        if (!advertised.empty() || field.core10) {
            catalog_row(path, field.name, "owner", field.core10 ? "core-1.0" : joined(advertised).c_str());
        } else if (catalog_kind(field.kind, "features2") || catalog_kind(field.kind, "properties2")) {
            catalog_row(path, field.name, "fixture-only", joined(field.providers).c_str());
        } else {
            catalog_row(path, field.name, field.kind, joined(field.providers).c_str());
        }
    }
    catalog_destroy_instance(driver);
    std::printf("CAT_DONE\t%s\t%zu\t%zu\n", path.label,
        sizeof(catalog_extensions) / sizeof(catalog_extensions[0]),
        sizeof(catalog_fields) / sizeof(catalog_fields[0]));
}
