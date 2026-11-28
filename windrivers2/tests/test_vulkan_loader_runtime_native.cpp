// SPDX-License-Identifier: MIT
// Behaviour that the installed Khronos loader implements itself, observed with
// the installed driver underneath it.
//
//   test_vulkan_loader_runtime_native.exe <vulkan-1.dll> <installed icd.dll>
//       <work directory> [--only=<group>]
//
// Groups:
//   inventory                what the loader and the driver report (printed;
//                            it supports triage and claims no extension)
//   direct-driver-loading    VK_LUNARG_direct_driver_loading
//   portability-enumeration  VK_KHR_portability_enumeration
//
// The loader reads VK_DRIVER_FILES only in a process that is not elevated, so
// the runner must run as an ordinary user. It refuses to run elevated (exit 2).
//
// A device that the loader reports counts only after it ran a GPU buffer copy
// whose destination is compared byte for byte.
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

unsigned checks, failures, copies_verified;
const char *group = "setup";

#define CHECK(expression) do { ++checks; if (!(expression)) { ++failures; \
    std::printf("FAIL [%s] line %d: %s\n", group, __LINE__, #expression); } } while (0)
#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\nRESULT fail\n", group, __LINE__, #expression); \
    std::fflush(stdout); TerminateProcess(GetCurrentProcess(), 1); } } while (0)

PFN_vkGetInstanceProcAddr loader_gipa;

template <class T> T as(PFN_vkVoidFunction raw)
{
    return reinterpret_cast<T>(reinterpret_cast<void *>(raw));
}

template <class T> T command(VkInstance instance, const char *name)
{
    return as<T>(loader_gipa(instance, name));
}

bool process_elevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return true;
    TOKEN_ELEVATION elevation{};
    DWORD bytes = 0;
    const bool known = GetTokenInformation(token, TokenElevation, &elevation,
        sizeof(elevation), &bytes);
    CloseHandle(token);
    return !known || elevation.TokenIsElevated;
}

std::vector<VkExtensionProperties> instance_extensions()
{
    auto enumerate = command<PFN_vkEnumerateInstanceExtensionProperties>(VK_NULL_HANDLE,
        "vkEnumerateInstanceExtensionProperties");
    REQUIRE(enumerate);
    uint32_t count = 0;
    REQUIRE(enumerate(nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    REQUIRE(enumerate(nullptr, &count, list.data()) == VK_SUCCESS);
    list.resize(count);
    return list;
}

const VkExtensionProperties *find(const std::vector<VkExtensionProperties> &list,
    const char *name)
{
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) return &item;
    return nullptr;
}

VkResult create_instance(const std::vector<const char *> &extensions, const void *chain,
    VkInstanceCreateFlags flags, VkInstance *out)
{
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pNext = chain;
    info.flags = flags;
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    *out = VK_NULL_HANDLE;
    return command<PFN_vkCreateInstance>(VK_NULL_HANDLE, "vkCreateInstance")(&info,
        nullptr, out);
}

void destroy_instance(VkInstance instance)
{
    command<PFN_vkDestroyInstance>(instance, "vkDestroyInstance")(instance, nullptr);
}

std::vector<VkPhysicalDevice> physical_devices(VkInstance instance)
{
    auto enumerate = command<PFN_vkEnumeratePhysicalDevices>(instance,
        "vkEnumeratePhysicalDevices");
    uint32_t count = 0;
    REQUIRE(enumerate(instance, &count, nullptr) == VK_SUCCESS);
    std::vector<VkPhysicalDevice> list(count);
    REQUIRE(enumerate(instance, &count, list.data()) == VK_SUCCESS);
    list.resize(count);
    return list;
}

// One 64 KiB buffer copy on the GPU with a fresh pattern; true when the
// destination holds it and the guard bytes around the copy are unchanged.
bool copy_on_device(VkInstance instance, VkPhysicalDevice physical, uint32_t seed)
{
    VkPhysicalDeviceProperties properties{};
    command<PFN_vkGetPhysicalDeviceProperties>(instance, "vkGetPhysicalDeviceProperties")(
        physical, &properties);
    std::printf("  physical device: %s vendor=%04x device=%04x api=%u.%u\n",
        properties.deviceName, properties.vendorID, properties.deviceID,
        VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion));
    if (properties.vendorID != 0x10de || properties.deviceID != 0x26b1) return false;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    VkDevice device = VK_NULL_HANDLE;
    REQUIRE(command<PFN_vkCreateDevice>(instance, "vkCreateDevice")(physical, &device_info,
        nullptr, &device) == VK_SUCCESS);
    auto gdpa = command<PFN_vkGetDeviceProcAddr>(instance, "vkGetDeviceProcAddr");
#define DEVICE(name) auto name = as<PFN_##name>(gdpa(device, #name)); REQUIRE(name)
    DEVICE(vkGetDeviceQueue); DEVICE(vkCreateBuffer); DEVICE(vkDestroyBuffer);
    DEVICE(vkGetBufferMemoryRequirements); DEVICE(vkAllocateMemory); DEVICE(vkFreeMemory);
    DEVICE(vkBindBufferMemory); DEVICE(vkMapMemory); DEVICE(vkCreateCommandPool);
    DEVICE(vkDestroyCommandPool); DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer); DEVICE(vkEndCommandBuffer); DEVICE(vkCmdCopyBuffer);
    DEVICE(vkCmdPipelineBarrier); DEVICE(vkCreateFence); DEVICE(vkDestroyFence);
    DEVICE(vkQueueSubmit); DEVICE(vkWaitForFences); DEVICE(vkDestroyDevice);
#undef DEVICE
    VkPhysicalDeviceMemoryProperties memory{};
    command<PFN_vkGetPhysicalDeviceMemoryProperties>(instance,
        "vkGetPhysicalDeviceMemoryProperties")(physical, &memory);
    uint32_t type = UINT32_MAX;
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
        if ((memory.memoryTypes[i].propertyFlags & wanted) == wanted) type = i;
    REQUIRE(type != UINT32_MAX);
    constexpr VkDeviceSize size = 65536, from = 4096, length = 32768;
    VkBuffer buffers[2]{};
    VkDeviceMemory memories[2]{};
    uint8_t *bytes[2]{};
    for (int i = 0; i < 2; ++i) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = i ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        REQUIRE(vkCreateBuffer(device, &info, nullptr, &buffers[i]) == VK_SUCCESS);
        VkMemoryRequirements needs{};
        vkGetBufferMemoryRequirements(device, buffers[i], &needs);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = type;
        REQUIRE(vkAllocateMemory(device, &allocate, nullptr, &memories[i]) == VK_SUCCESS);
        REQUIRE(vkBindBufferMemory(device, buffers[i], memories[i], 0) == VK_SUCCESS);
        void *pointer = nullptr;
        REQUIRE(vkMapMemory(device, memories[i], 0, VK_WHOLE_SIZE, 0, &pointer) == VK_SUCCESS);
        bytes[i] = static_cast<uint8_t *>(pointer);
    }
    uint32_t state = seed | 1u;
    for (VkDeviceSize i = 0; i < size; ++i) {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        bytes[0][i] = static_cast<uint8_t>(state >> 9);
    }
    std::memset(bytes[1], 0x5a, size);
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    REQUIRE(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    REQUIRE(vkAllocateCommandBuffers(device, &allocate, &commands) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    REQUIRE(vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS);
    const VkBufferCopy region{from, from, length};
    vkCmdCopyBuffer(commands, buffers[0], buffers[1], 1, &region);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    REQUIRE(vkEndCommandBuffer(commands) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    REQUIRE(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    REQUIRE(vkWaitForFences(device, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
    bool good = true;
    for (VkDeviceSize i = 0; i < size; ++i) {
        const uint8_t want = i >= from && i < from + length ? bytes[0][i] : 0x5a;
        good = good && bytes[1][i] == want;
    }
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    for (int i = 0; i < 2; ++i) {
        vkDestroyBuffer(device, buffers[i], nullptr);
        vkFreeMemory(device, memories[i], nullptr);
    }
    vkDestroyDevice(device, nullptr);
    if (good) ++copies_verified;
    std::printf("  GPU copy readback: %s\n", good ? "exact" : "WRONG");
    return good;
}

// Creates an instance, expects `devices` physical devices and runs the copy on
// every one of them.
void expect_devices(const char *label, VkResult want, uint32_t devices,
    const std::vector<const char *> &extensions, const void *chain,
    VkInstanceCreateFlags flags)
{
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = create_instance(extensions, chain, flags, &instance);
    std::printf("%s: vkCreateInstance=%d\n", label, result);
    CHECK(result == want);
    if (result != VK_SUCCESS) return;
    const auto list = physical_devices(instance);
    std::printf("  physical devices: %u\n", static_cast<unsigned>(list.size()));
    CHECK(list.size() == devices);
    uint32_t seed = static_cast<uint32_t>(std::strlen(label)) * 2654435761u;
    for (VkPhysicalDevice physical : list) CHECK(copy_on_device(instance, physical, ++seed));
    destroy_instance(instance);
}

void override_drivers(const char *value)
{
    REQUIRE(SetEnvironmentVariableA("VK_DRIVER_FILES", value));
    // The CRT keeps its own copy of the environment.
    _putenv_s("VK_DRIVER_FILES", value ? value : "");
}

// ---- inventory ---------------------------------------------------------------
void inventory()
{
    auto version = command<PFN_vkEnumerateInstanceVersion>(VK_NULL_HANDLE,
        "vkEnumerateInstanceVersion");
    uint32_t loader_version = VK_API_VERSION_1_0;
    if (version) CHECK(version(&loader_version) == VK_SUCCESS);
    std::printf("loader instance version %u.%u.%u\n", VK_VERSION_MAJOR(loader_version),
        VK_VERSION_MINOR(loader_version), VK_VERSION_PATCH(loader_version));
    auto layers = command<PFN_vkEnumerateInstanceLayerProperties>(VK_NULL_HANDLE,
        "vkEnumerateInstanceLayerProperties");
    uint32_t count = 0;
    CHECK(layers(&count, nullptr) == VK_SUCCESS);
    std::vector<VkLayerProperties> layer_list(count);
    CHECK(layers(&count, layer_list.data()) == VK_SUCCESS);
    std::printf("INVENTORY layers=%u\n", count);
    for (const auto &layer : layer_list)
        std::printf("INVENTORY layer %s spec=%u.%u\n", layer.layerName,
            VK_VERSION_MAJOR(layer.specVersion), VK_VERSION_MINOR(layer.specVersion));
    const auto extensions = instance_extensions();
    for (const auto &item : extensions)
        std::printf("INVENTORY instance-extension %s %u\n", item.extensionName,
            item.specVersion);
    for (int with_properties2 = 0; with_properties2 < 2; ++with_properties2) {
        std::vector<const char *> enabled;
        if (with_properties2) enabled.push_back("VK_KHR_get_physical_device_properties2");
        VkInstance instance = VK_NULL_HANDLE;
        REQUIRE(create_instance(enabled, nullptr, 0, &instance) == VK_SUCCESS);
        const auto devices = physical_devices(instance);
        CHECK(devices.size() == 1);
        auto enumerate = command<PFN_vkEnumerateDeviceExtensionProperties>(instance,
            "vkEnumerateDeviceExtensionProperties");
        for (VkPhysicalDevice physical : devices) {
            VkPhysicalDeviceProperties properties{};
            command<PFN_vkGetPhysicalDeviceProperties>(instance,
                "vkGetPhysicalDeviceProperties")(physical, &properties);
            std::printf("INVENTORY device api=%u.%u properties2=%d\n",
                VK_VERSION_MAJOR(properties.apiVersion),
                VK_VERSION_MINOR(properties.apiVersion), with_properties2);
            uint32_t total = 0;
            CHECK(enumerate(physical, nullptr, &total, nullptr) == VK_SUCCESS);
            std::vector<VkExtensionProperties> list(total);
            CHECK(enumerate(physical, nullptr, &total, list.data()) == VK_SUCCESS);
            for (uint32_t i = 0; i < total; ++i)
                std::printf("INVENTORY device-extension properties2=%d %s %u\n",
                    with_properties2, list[i].extensionName, list[i].specVersion);
        }
        destroy_instance(instance);
    }
}

// ---- VK_LUNARG_direct_driver_loading -----------------------------------------
PFN_vkGetInstanceProcAddr driver_gipa;
unsigned driver_lookups, driver_create_instance_lookups;

// The application's entry point for the driver. It forwards to the installed
// driver and counts, which shows that the loader uses the pointer it was given.
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL counting_gipa(VkInstance instance,
    const char *name)
{
    ++driver_lookups;
    if (name && !std::strcmp(name, "vkCreateInstance")) ++driver_create_instance_lookups;
    return driver_gipa(instance, name);
}

void direct_driver_loading(const char *absent_manifest)
{
    const auto list = instance_extensions();
    const auto *listed = find(list, VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
    CHECK(listed && listed->specVersion == VK_LUNARG_DIRECT_DRIVER_LOADING_SPEC_VERSION);

    VkDirectDriverLoadingInfoLUNARG drivers[2]{};
    for (auto &driver : drivers) {
        driver.sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG;
        driver.pfnGetInstanceProcAddr =
            reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(counting_gipa);
    }
    VkDirectDriverLoadingListLUNARG request{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    request.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    request.driverCount = 1;
    request.pDrivers = drivers;
    const std::vector<const char *> enabled{VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME};

    // The override leaves the loader no driver of its own to find.
    override_drivers(absent_manifest);
    expect_devices("control: no driver to discover", VK_ERROR_INCOMPATIBLE_DRIVER, 0, {},
        nullptr, 0);
    CHECK(driver_lookups == 0);
    expect_devices("exclusive, nothing to discover", VK_SUCCESS, 1, enabled, &request, 0);
    CHECK(driver_lookups > 0 && driver_create_instance_lookups > 0);
    expect_devices("inclusive, nothing to discover", VK_SUCCESS, 1, enabled,
        (request.mode = VK_DIRECT_DRIVER_LOADING_MODE_INCLUSIVE_LUNARG, &request), 0);

    // With the installed driver discoverable again, the two modes differ.
    override_drivers(nullptr);
    unsigned before = driver_lookups;
    expect_devices("control: discovery without the extension", VK_SUCCESS, 1, {}, nullptr, 0);
    CHECK(driver_lookups == before);
    request.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    before = driver_lookups;
    expect_devices("exclusive hides the discovered driver", VK_SUCCESS, 1, enabled,
        &request, 0);
    CHECK(driver_lookups > before);
    request.mode = VK_DIRECT_DRIVER_LOADING_MODE_INCLUSIVE_LUNARG;
    before = driver_lookups;
    expect_devices("inclusive adds to the discovered driver", VK_SUCCESS, 2, enabled,
        &request, 0);
    CHECK(driver_lookups > before);
    // Every list entry is loaded.
    request.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    request.driverCount = 2;
    expect_devices("exclusive with two list entries", VK_SUCCESS, 2, enabled, &request, 0);
}

// ---- VK_KHR_portability_enumeration -------------------------------------------
std::string json_path(const char *path)
{
    std::string out;
    for (; *path; ++path) {
        if (*path == '\\' || *path == '"') out += '\\';
        out += *path;
    }
    return out;
}

std::string write_manifest(const std::string &directory, const char *name,
    const char *library, bool portability)
{
    const std::string path = directory + "\\" + name;
    FILE *file = std::fopen(path.c_str(), "wb");
    REQUIRE(file);
    std::fprintf(file, "{\"file_format_version\":\"1.0.1\",\"ICD\":{"
        "\"library_path\":\"%s\",\"api_version\":\"1.0.0\"%s}}\n",
        json_path(library).c_str(), portability ? ",\"is_portability_driver\":true" : "");
    REQUIRE(std::fclose(file) == 0);
    return path;
}

void portability_enumeration(const char *library, const std::string &directory)
{
    const auto list = instance_extensions();
    const auto *listed = find(list, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    CHECK(listed && listed->specVersion >= 1);

    const std::string plain = write_manifest(directory, "plain-driver.json", library, false);
    const std::string marked =
        write_manifest(directory, "portability-driver.json", library, true);
    const std::vector<const char *> enabled{VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME};
    const VkInstanceCreateFlags flag = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;

    // The control manifest differs from the marked one only in the marker.
    override_drivers(plain.c_str());
    expect_devices("control: unmarked driver, no extension", VK_SUCCESS, 1, {}, nullptr, 0);
    expect_devices("unmarked driver, extension and flag", VK_SUCCESS, 1, enabled, nullptr,
        flag);

    override_drivers(marked.c_str());
    expect_devices("portability driver, no extension", VK_ERROR_INCOMPATIBLE_DRIVER, 0, {},
        nullptr, 0);
    expect_devices("portability driver, extension without flag",
        VK_ERROR_INCOMPATIBLE_DRIVER, 0, enabled, nullptr, 0);
    expect_devices("portability driver, extension and flag", VK_SUCCESS, 1, enabled,
        nullptr, flag);
    override_drivers(nullptr);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = nullptr;
    if (argc == 5 && !std::strncmp(argv[4], "--only=", 7)) only = argv[4] + 7;
    else if (argc != 4) {
        std::puts("usage: <vulkan-1.dll> <installed icd.dll> <work directory> "
            "[--only=<group>]");
        return 2;
    }
    const bool elevated = process_elevated();
    std::printf("elevated=%d\n", elevated);
    if (elevated) {
        std::puts("RESULT not-run: the loader ignores VK_DRIVER_FILES in an elevated process");
        return 2;
    }
    HMODULE loader = LoadLibraryA(argv[1]);
    REQUIRE(loader);
    loader_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    REQUIRE(loader_gipa);
    HMODULE driver = LoadLibraryA(argv[2]);
    REQUIRE(driver);
    driver_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(driver, "vk_icdGetInstanceProcAddr")));
    REQUIRE(driver_gipa);
    const std::string directory = argv[3];
    const std::string absent = directory + "\\no-such-driver.json";
    override_drivers(nullptr);

    unsigned ran = 0;
    const auto run = [&](const char *name, const char *rows, auto &&body) {
        if (only && std::strcmp(only, name)) return;
        group = name;
        std::printf("group %s\n", name);
        const unsigned before = failures;
        body();
        std::printf("%s %s %s\n", failures == before ? "PASS" : "FAIL", name, rows);
        ++ran;
    };
    run("inventory", "(no row)", [&] { inventory(); });
    run("direct-driver-loading", "VK_LUNARG_direct_driver_loading",
        [&] { direct_driver_loading(absent.c_str()); });
    run("portability-enumeration", "VK_KHR_portability_enumeration",
        [&] { portability_enumeration(argv[2], directory); });
    if (!ran) { std::puts("RESULT fail: unknown group"); return 2; }
    std::printf("RESULT %s: checks=%u failures=%u gpu_copies_verified=%u\n",
        failures ? "fail" : "pass", checks, failures, copies_verified);
    return failures ? 1 : 0;
}
