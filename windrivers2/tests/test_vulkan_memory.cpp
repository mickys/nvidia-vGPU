// SPDX-License-Identifier: MIT
// Device memory, buffers and buffer transfer commands on the transfer queue.
//
// Native:  test_vulkan_memory.exe <vulkan-1.dll> <icd.dll>
//   Runs through the Khronos loader, which loads exactly the named ICD with
//   VK_LUNARG_direct_driver_loading (exclusive mode, works when elevated).
// Offline: built with OSVGPU_TEST_FAKE_KMT and linked against the fixture ICD;
//   the same checks run with tests/vulkan_fake_kmt.hpp performing the copies.
//
// Every result is verified byte for byte against a CPU model of the buffer.
// Readbacks follow the Vulkan memory model: each command buffer ends with a
// transfer-write to host-read dependency, the host waits on a fence, and mapped
// memory is flushed after host writes and invalidated before host reads (the
// advertised type is coherent, where both are permitted no-ops). Every byte a
// submission writes is first set to a value that differs from the expected one.
//
// The native program makes valid Vulkan calls only. Malformed or invalid inputs
// are compiled into the fixture alone (OSVGPU_TEST_FAKE_KMT): its last section,
// "robustness", and a few marked blocks. They are counted separately and
// support no conformance or per-command claim.
#ifdef OSVGPU_TEST_FAKE_KMT
#include "vulkan_fake_kmt.hpp"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef OSVGPU_TEST_FAKE_KMT
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

static unsigned failures, checks;
static unsigned robustness_failures, robustness_checks;
static const char *section = "setup";
static unsigned section_failures;
#define CHECK(expression) do { ++checks; if (!(expression)) { \
    ++failures; ++section_failures; \
    std::printf("FAIL [%s] line %d: %s\n", section, __LINE__, #expression); } } while (0)
#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\nRESULT fail\n", section, __LINE__, #expression); \
    std::fflush(stdout); std::exit(1); } } while (0)
// Behaviour on malformed or invalid input. Not valid-usage evidence.
#define ROBUST(expression) do { ++robustness_checks; if (!(expression)) { \
    ++robustness_failures; ++section_failures; \
    std::printf("FAIL [%s] line %d: %s\n", section, __LINE__, #expression); } } while (0)

static void begin_section(const char *name) { section = name; section_failures = 0; }
static void end_section(const char *commands)
{
    std::printf("%s [%s] %s\n", section_failures ? "FAILED" : "ok", section, commands);
    std::fflush(stdout);
}

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static PFN_vkGetDeviceProcAddr gdpa;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkPhysicalDeviceLimits limits;
static uint32_t host_type = UINT32_MAX;
static bool has_map_memory2;
static bool has_memory_budget, has_dedicated_allocation;

#define INSTANCE_FN(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
#define DEVICE_FN(name) auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name))

static uint32_t random_state = 0x2545f491u;
static uint32_t next_random()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}
static void fill_random(std::vector<uint8_t> &bytes)
{ for (auto &byte : bytes) byte = static_cast<uint8_t>(next_random() >> 11); }

static size_t first_difference(const void *a, const void *b, size_t bytes)
{
    const auto *x = static_cast<const uint8_t *>(a), *y = static_cast<const uint8_t *>(b);
    for (size_t i = 0; i < bytes; ++i) if (x[i] != y[i]) return i;
    return bytes;
}

// ---- counting allocator -------------------------------------------------
struct allocation_counter { long live = 0; long total = 0; };
static void *VKAPI_CALL counted_allocate(void *user, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    auto *counter = static_cast<allocation_counter *>(user);
    void *pointer = _aligned_malloc(size, alignment < sizeof(void *) ? sizeof(void *) : alignment);
    if (pointer) { ++counter->live; ++counter->total; }
    return pointer;
}
static void *VKAPI_CALL counted_reallocate(void *, void *original, size_t size, size_t alignment,
    VkSystemAllocationScope)
{ return _aligned_realloc(original, size, alignment); }
static void VKAPI_CALL counted_free(void *user, void *pointer)
{
    if (!pointer) return;
    --static_cast<allocation_counter *>(user)->live;
    _aligned_free(pointer);
}

// ---- setup --------------------------------------------------------------
static void create_instance_and_pick(const char *loader_path, const char *icd_path)
{
    std::vector<const char *> extensions{
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
#ifdef OSVGPU_TEST_FAKE_KMT
    (void)loader_path; (void)icd_path;
    gipa = vk_icdGetInstanceProcAddr;
    std::puts("mode=offline-fixture (fake KMT executes copies on the CPU)");
#else
    HMODULE loader = LoadLibraryA(loader_path);
    REQUIRE(loader);
    HMODULE icd = LoadLibraryA(icd_path);
    REQUIRE(icd);
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    REQUIRE(gipa);
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(
        reinterpret_cast<void *>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr")));
    REQUIRE(driver.pfnGetInstanceProcAddr);
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    info.pNext = &list;
    extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
    char module_path[MAX_PATH]{};
    GetModuleFileNameA(loader, module_path, MAX_PATH);
    std::printf("mode=native loader=%s\n", module_path);
    GetModuleFileNameA(icd, module_path, MAX_PATH);
    std::printf("icd=%s\n", module_path);
#endif
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    REQUIRE(vkCreateInstance);
    REQUIRE(vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS);
#ifdef OSVGPU_TEST_FAKE_KMT
    const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
        osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#endif
    INSTANCE_FN(vkEnumeratePhysicalDevices);
    INSTANCE_FN(vkGetPhysicalDeviceProperties);
    uint32_t count = 0;
    REQUIRE(vkEnumeratePhysicalDevices(instance, &count, nullptr) == VK_SUCCESS && count == 1);
    REQUIRE(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    limits = properties.limits;
    std::printf("device=%s vendor=%04x device_id=%04x api=%u.%u\n", properties.deviceName,
        properties.vendorID, properties.deviceID, VK_VERSION_MAJOR(properties.apiVersion),
        VK_VERSION_MINOR(properties.apiVersion));
    REQUIRE(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
}

static void test_memory_properties()
{
    begin_section("memory-properties");
    INSTANCE_FN(vkGetPhysicalDeviceMemoryProperties);
    INSTANCE_FN(vkGetPhysicalDeviceMemoryProperties2KHR);
    REQUIRE(vkGetPhysicalDeviceMemoryProperties && vkGetPhysicalDeviceMemoryProperties2KHR);
    std::memset(&memory_properties, 0xee, sizeof(memory_properties));
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    REQUIRE(memory_properties.memoryTypeCount >= 1 &&
        memory_properties.memoryTypeCount <= VK_MAX_MEMORY_TYPES);
    REQUIRE(memory_properties.memoryHeapCount >= 1 &&
        memory_properties.memoryHeapCount <= VK_MAX_MEMORY_HEAPS);
    bool local_heap = false, local_type = false;
    for (uint32_t i = 0; i < memory_properties.memoryHeapCount; ++i) {
        std::printf("heap %u size=%llu flags=0x%x\n", i,
            static_cast<unsigned long long>(memory_properties.memoryHeaps[i].size),
            memory_properties.memoryHeaps[i].flags);
        local_heap |= !!(memory_properties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
    }
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        const auto &type = memory_properties.memoryTypes[i];
        std::printf("type %u heap=%u flags=0x%x\n", i, type.heapIndex, type.propertyFlags);
        CHECK(type.heapIndex < memory_properties.memoryHeapCount);
        // DEVICE_LOCAL on a type requires DEVICE_LOCAL on its heap.
        if (type.propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            local_type = true;
            CHECK(memory_properties.memoryHeaps[type.heapIndex].flags &
                VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
        }
        CHECK(!(type.propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT));
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (host_type == UINT32_MAX && (type.propertyFlags & wanted) == wanted) host_type = i;
    }
    REQUIRE(host_type != UINT32_MAX);
    CHECK(local_heap);
    CHECK(local_type);
    VkPhysicalDeviceMemoryProperties2 second{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    std::memset(&second.memoryProperties, 0xee, sizeof(second.memoryProperties));
    vkGetPhysicalDeviceMemoryProperties2KHR(physical, &second);
    CHECK(second.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);
    CHECK(second.pNext == nullptr);
    CHECK(second.memoryProperties.memoryTypeCount == memory_properties.memoryTypeCount);
    CHECK(second.memoryProperties.memoryHeapCount == memory_properties.memoryHeapCount);
    bool local_heap2 = false, local_type2 = false;
    for (uint32_t i = 0; i < second.memoryProperties.memoryHeapCount &&
             i < VK_MAX_MEMORY_HEAPS; ++i)
        local_heap2 |= !!(second.memoryProperties.memoryHeaps[i].flags &
            VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
    for (uint32_t i = 0; i < second.memoryProperties.memoryTypeCount &&
             i < VK_MAX_MEMORY_TYPES; ++i)
        local_type2 |= !!(second.memoryProperties.memoryTypes[i].propertyFlags &
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    CHECK(local_heap2);
    CHECK(local_type2);
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i)
        CHECK(!std::memcmp(&second.memoryProperties.memoryTypes[i],
            &memory_properties.memoryTypes[i], sizeof(VkMemoryType)));
    for (uint32_t i = 0; i < memory_properties.memoryHeapCount; ++i)
        CHECK(second.memoryProperties.memoryHeaps[i].size == memory_properties.memoryHeaps[i].size &&
            second.memoryProperties.memoryHeaps[i].flags == memory_properties.memoryHeaps[i].flags);
    end_section("vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties2KHR");
}

static VkDevice make_device(const std::vector<const char *> &extensions)
{
    INSTANCE_FN(vkCreateDevice);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    VkDevice created = VK_NULL_HANDLE;
    const VkResult result = vkCreateDevice(physical, &info, nullptr, &created);
    if (result != VK_SUCCESS) std::printf("vkCreateDevice result=%d\n", result);
    return result == VK_SUCCESS ? created : VK_NULL_HANDLE;
}

static void create_test_device()
{
    begin_section("device");
    INSTANCE_FN(vkEnumerateDeviceExtensionProperties);
    INSTANCE_FN(vkGetDeviceProcAddr);
    gdpa = vkGetDeviceProcAddr;
    uint32_t count = 0;
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> available(count);
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data()) ==
        VK_SUCCESS);
    for (const auto &extension : available) {
        if (!std::strcmp(extension.extensionName, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME))
            has_map_memory2 = true;
        if (!std::strcmp(extension.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
            has_memory_budget = extension.specVersion == VK_EXT_MEMORY_BUDGET_SPEC_VERSION;
        if (!std::strcmp(extension.extensionName, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME))
            has_dedicated_allocation =
                extension.specVersion == VK_KHR_DEDICATED_ALLOCATION_SPEC_VERSION;
    }
    CHECK(has_map_memory2);
    CHECK(has_memory_budget);
    CHECK(has_dedicated_allocation);

    // A device without the extensions must not expose their commands.
    device = make_device({});
    REQUIRE(device);
    {
        DEVICE_FN(vkDestroyDevice);
        CHECK(!gdpa(device, "vkMapMemory2KHR"));
        CHECK(!gdpa(device, "vkUnmapMemory2KHR"));
        CHECK(!gdpa(device, "vkBindBufferMemory2KHR"));
        CHECK(!gdpa(device, "vkGetBufferMemoryRequirements2KHR"));
        CHECK(gdpa(device, "vkGetDeviceMemoryCommitment") != nullptr);
        vkDestroyDevice(device, nullptr);
    }
    std::vector<const char *> extensions{VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME};
    if (has_map_memory2) extensions.push_back(VK_KHR_MAP_MEMORY_2_EXTENSION_NAME);
    if (has_memory_budget) extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    if (has_dedicated_allocation)
        extensions.push_back(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME);
    device = make_device(extensions);
    REQUIRE(device);
    DEVICE_FN(vkGetDeviceQueue);
    REQUIRE(vkGetDeviceQueue);
    vkGetDeviceQueue(device, 0, 0, &queue);
    REQUIRE(queue);
    end_section("device creation with VK_KHR_maintenance1/bind_memory2/get_memory_requirements2/map_memory2");
}

static VkDeviceMemory allocate(VkDeviceSize size, const void *next = nullptr)
{
    DEVICE_FN(vkAllocateMemory);
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.pNext = next;
    info.allocationSize = size;
    info.memoryTypeIndex = host_type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const VkResult result = vkAllocateMemory(device, &info, nullptr, &memory);
    if (result != VK_SUCCESS) std::printf("vkAllocateMemory(%llu) result=%d\n",
        static_cast<unsigned long long>(size), result);
    return result == VK_SUCCESS ? memory : VK_NULL_HANDLE;
}

static void test_device_memory()
{
    begin_section("device-memory");
    DEVICE_FN(vkAllocateMemory); DEVICE_FN(vkFreeMemory);
    DEVICE_FN(vkMapMemory); DEVICE_FN(vkUnmapMemory);
    DEVICE_FN(vkFlushMappedMemoryRanges); DEVICE_FN(vkInvalidateMappedMemoryRanges);
    REQUIRE(vkAllocateMemory && vkFreeMemory && vkMapMemory && vkUnmapMemory &&
        vkFlushMappedMemoryRanges && vkInvalidateMappedMemoryRanges);

    for (const VkDeviceSize size : {VkDeviceSize{1}, VkDeviceSize{4096}, VkDeviceSize{65537},
             VkDeviceSize{16u << 20}, VkDeviceSize{64u << 20}}) {
        VkDeviceMemory memory = allocate(size);
        REQUIRE(memory);
        void *data = nullptr;
        REQUIRE(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS && data);
        CHECK(!(reinterpret_cast<uintptr_t>(data) % limits.minMemoryMapAlignment));
        std::vector<uint8_t> model(static_cast<size_t>(size));
        fill_random(model);
        std::memcpy(data, model.data(), model.size());
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = memory;
        range.size = VK_WHOLE_SIZE;
        CHECK(vkFlushMappedMemoryRanges(device, 1, &range) == VK_SUCCESS);
        vkUnmapMemory(device, memory);
        data = nullptr;
        REQUIRE(vkMapMemory(device, memory, 0, size, 0, &data) == VK_SUCCESS && data);
        CHECK(vkInvalidateMappedMemoryRanges(device, 1, &range) == VK_SUCCESS);
        CHECK(first_difference(data, model.data(), model.size()) == model.size());
        // Free while mapped is permitted and unmaps implicitly.
        vkFreeMemory(device, memory, nullptr);
    }

    // Sub-range mapping: pointer alignment, contents, and ranges.
    VkDeviceMemory memory = allocate(8192);
    REQUIRE(memory);
    void *data = nullptr;
    REQUIRE(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
    for (uint32_t i = 0; i < 8192; ++i) static_cast<uint8_t *>(data)[i] = static_cast<uint8_t>(i * 7);
    vkUnmapMemory(device, memory);
    REQUIRE(vkMapMemory(device, memory, 1000, 3000, 0, &data) == VK_SUCCESS);
    CHECK(!((reinterpret_cast<uintptr_t>(data) - 1000) % limits.minMemoryMapAlignment));
    CHECK(static_cast<uint8_t *>(data)[0] == static_cast<uint8_t>(1000 * 7));
    CHECK(static_cast<uint8_t *>(data)[2999] == static_cast<uint8_t>(3999 * 7));
    // The ranges' offsets and sizes are multiples of the atom size.
    REQUIRE(limits.nonCoherentAtomSize && !(512 % limits.nonCoherentAtomSize));
    VkMappedMemoryRange ranges[2]{};
    for (auto &range : ranges) {
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = memory;
    }
    ranges[0].offset = 1024; ranges[0].size = 512;
    // VK_WHOLE_SIZE ends at the end of the current mapping (offset 4000).
    ranges[1].offset = 2048; ranges[1].size = VK_WHOLE_SIZE;
    CHECK(vkFlushMappedMemoryRanges(device, 2, ranges) == VK_SUCCESS);
    CHECK(vkInvalidateMappedMemoryRanges(device, 2, ranges) == VK_SUCCESS);
    vkUnmapMemory(device, memory);
    vkFreeMemory(device, memory, nullptr);
    vkFreeMemory(device, VK_NULL_HANDLE, nullptr);

    // Host callbacks balance.
    allocation_counter counter;
    const VkAllocationCallbacks callbacks{&counter, counted_allocate, counted_reallocate,
        counted_free, nullptr, nullptr};
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = 12345;
    info.memoryTypeIndex = host_type;
    memory = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(device, &info, &callbacks, &memory) == VK_SUCCESS);
    vkFreeMemory(device, memory, &callbacks);
    CHECK(counter.total > 0 && counter.live == 0);
    // Heap exhaustion with allocations that each fit the heap: this driver
    // backs the heap with system memory and does not overcommit it.
    const VkDeviceSize heap_bytes = memory_properties.memoryHeaps[
        memory_properties.memoryTypes[host_type].heapIndex].size;
    const VkDeviceSize large = heap_bytes / 2 + (64u << 20);
    VkDeviceMemory first_large = allocate(large);
    CHECK(first_large != VK_NULL_HANDLE);
    info.allocationSize = large;
    memory = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(device, &info, nullptr, &memory) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(memory == VK_NULL_HANDLE);
    vkFreeMemory(device, first_large, nullptr);
    end_section("vkAllocateMemory vkFreeMemory vkMapMemory vkUnmapMemory "
        "vkFlushMappedMemoryRanges vkInvalidateMappedMemoryRanges");
}

static void test_map_memory2()
{
    begin_section("map-memory2");
    DEVICE_FN(vkFreeMemory); DEVICE_FN(vkMapMemory); DEVICE_FN(vkUnmapMemory);
    DEVICE_FN(vkMapMemory2KHR); DEVICE_FN(vkUnmapMemory2KHR);
    CHECK(vkMapMemory2KHR != nullptr);
    CHECK(vkUnmapMemory2KHR != nullptr);
    if (vkMapMemory2KHR && vkUnmapMemory2KHR) {
        VkDeviceMemory memory = allocate(65536);
        REQUIRE(memory);
        VkMemoryMapInfoKHR map{VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR};
        map.memory = memory;
        map.offset = 4160;
        map.size = VK_WHOLE_SIZE;
        void *data = nullptr;
        REQUIRE(vkMapMemory2KHR(device, &map, &data) == VK_SUCCESS && data);
        CHECK(!((reinterpret_cast<uintptr_t>(data) - 4160) % limits.minMemoryMapAlignment));
        std::vector<uint8_t> model(65536 - 4160);
        fill_random(model);
        std::memcpy(data, model.data(), model.size());
        VkMemoryUnmapInfoKHR unmap{VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR};
        unmap.memory = memory;
        CHECK(vkUnmapMemory2KHR(device, &unmap) == VK_SUCCESS);
        REQUIRE(vkMapMemory(device, memory, 4160, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
        CHECK(first_difference(data, model.data(), model.size()) == model.size());
        vkUnmapMemory(device, memory);
        // And the converse: legacy writes are visible through a map2 mapping.
        map.offset = 0;
        map.size = 128;
        REQUIRE(vkMapMemory2KHR(device, &map, &data) == VK_SUCCESS);
        std::memset(data, 0x6b, 128);
        CHECK(vkUnmapMemory2KHR(device, &unmap) == VK_SUCCESS);
        REQUIRE(vkMapMemory2KHR(device, &map, &data) == VK_SUCCESS);
        CHECK(static_cast<uint8_t *>(data)[127] == 0x6b);
        CHECK(vkUnmapMemory2KHR(device, &unmap) == VK_SUCCESS);
        vkFreeMemory(device, memory, nullptr);
    }
    end_section("vkMapMemory2KHR vkUnmapMemory2KHR");
}

static void test_buffer_objects()
{
    begin_section("buffer-objects");
    DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkDestroyBuffer);
    DEVICE_FN(vkGetBufferMemoryRequirements); DEVICE_FN(vkGetBufferMemoryRequirements2KHR);
    DEVICE_FN(vkBindBufferMemory); DEVICE_FN(vkBindBufferMemory2KHR);
    DEVICE_FN(vkFreeMemory);
    REQUIRE(vkCreateBuffer && vkDestroyBuffer && vkGetBufferMemoryRequirements &&
        vkGetBufferMemoryRequirements2KHR && vkBindBufferMemory && vkBindBufferMemory2KHR);
    const VkBufferUsageFlags usages[] = {VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    for (const VkDeviceSize size : {VkDeviceSize{1}, VkDeviceSize{4095}, VkDeviceSize{4096},
             VkDeviceSize{4097}, VkDeviceSize{1000003}, VkDeviceSize{16u << 20}})
        for (const VkBufferUsageFlags usage : usages) {
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = size;
            info.usage = usage;
            VkBuffer buffer = VK_NULL_HANDLE;
            REQUIRE(vkCreateBuffer(device, &info, nullptr, &buffer) == VK_SUCCESS && buffer);
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, buffer, &requirements);
            CHECK(requirements.size >= size);
            CHECK(requirements.alignment && !(requirements.alignment & (requirements.alignment - 1)));
            CHECK(requirements.memoryTypeBits & (1u << host_type));
            CHECK(!(requirements.memoryTypeBits >> memory_properties.memoryTypeCount));
            VkBufferMemoryRequirementsInfo2 query{VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2};
            query.buffer = buffer;
            VkMemoryRequirements2 second{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
            vkGetBufferMemoryRequirements2KHR(device, &query, &second);
            CHECK(second.memoryRequirements.size == requirements.size &&
                second.memoryRequirements.alignment == requirements.alignment &&
                second.memoryRequirements.memoryTypeBits == requirements.memoryTypeBits);
            VkDeviceMemory memory = allocate(requirements.size);
            REQUIRE(memory);
            CHECK(vkBindBufferMemory(device, buffer, memory, 0) == VK_SUCCESS);
            vkDestroyBuffer(device, buffer, nullptr);
            vkFreeMemory(device, memory, nullptr);
        }
    // The queue family array is ignored under exclusive sharing.
    const uint32_t ignored_family = 7;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 4096;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    info.queueFamilyIndexCount = 1;
    info.pQueueFamilyIndices = &ignored_family;
    CHECK(vkCreateBuffer(device, &info, nullptr, &buffer) == VK_SUCCESS);
    vkDestroyBuffer(device, buffer, nullptr);
    info.queueFamilyIndexCount = 0;
    info.pQueueFamilyIndices = nullptr;
    buffer = VK_NULL_HANDLE;
    // Host callbacks balance.
    allocation_counter counter;
    const VkAllocationCallbacks callbacks{&counter, counted_allocate, counted_reallocate,
        counted_free, nullptr, nullptr};
    CHECK(vkCreateBuffer(device, &info, &callbacks, &buffer) == VK_SUCCESS);
    vkDestroyBuffer(device, buffer, &callbacks);
    CHECK(counter.total > 0 && counter.live == 0);
    vkDestroyBuffer(device, VK_NULL_HANDLE, nullptr);
    end_section("vkCreateBuffer vkDestroyBuffer vkGetBufferMemoryRequirements "
        "vkGetBufferMemoryRequirements2KHR vkBindBufferMemory");
}

// ---- transfer harness ---------------------------------------------------
// Several buffers suballocated from one persistently mapped memory object.
struct Pool {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
    std::vector<VkBuffer> buffers;
    std::vector<VkDeviceSize> offsets, sizes;
    std::vector<std::vector<uint8_t>> model;
    struct Range { size_t buffer; VkDeviceSize offset, size; };
    std::vector<Range> written; // by the commands modelled since the last run

    // Make host writes available to the device, and device writes that a
    // barrier made available to the host domain visible to host reads.
    void flush()
    {
        DEVICE_FN(vkFlushMappedMemoryRanges);
        const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr,
            memory, 0, VK_WHOLE_SIZE};
        CHECK(vkFlushMappedMemoryRanges(device, 1, &range) == VK_SUCCESS);
    }
    void invalidate()
    {
        DEVICE_FN(vkInvalidateMappedMemoryRanges);
        const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr,
            memory, 0, VK_WHOLE_SIZE};
        CHECK(vkInvalidateMappedMemoryRanges(device, 1, &range) == VK_SUCCESS);
    }
    void host_write(size_t buffer)
    {
        std::memcpy(mapped + offsets[buffer], model[buffer].data(), model[buffer].size());
        flush();
    }
    // Before a submission: every byte it will write gets the complement of the
    // expected value, so a command that does nothing cannot match.
    void seed_mismatch()
    {
        for (const Range &range : written)
            for (VkDeviceSize i = 0; i < range.size; ++i)
                mapped[offsets[range.buffer] + range.offset + i] = static_cast<uint8_t>(
                    ~model[range.buffer][static_cast<size_t>(range.offset + i)]);
        written.clear();
        flush();
    }

    void create(const std::vector<VkDeviceSize> &wanted, bool bind2)
    {
        DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkGetBufferMemoryRequirements);
        DEVICE_FN(vkBindBufferMemory); DEVICE_FN(vkBindBufferMemory2KHR);
        DEVICE_FN(vkMapMemory);
        VkDeviceSize total = 0;
        for (const VkDeviceSize size : wanted) {
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = size;
            info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VkBuffer buffer = VK_NULL_HANDLE;
            REQUIRE(vkCreateBuffer(device, &info, nullptr, &buffer) == VK_SUCCESS);
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, buffer, &requirements);
            total = (total + requirements.alignment - 1) & ~(requirements.alignment - 1);
            buffers.push_back(buffer);
            offsets.push_back(total);
            sizes.push_back(size);
            total += requirements.size;
        }
        memory = allocate(total);
        REQUIRE(memory);
        if (bind2) {
            std::vector<VkBindBufferMemoryInfo> infos(buffers.size());
            for (size_t i = 0; i < buffers.size(); ++i) {
                infos[i] = {VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO, nullptr,
                    buffers[i], memory, offsets[i]};
            }
            REQUIRE(vkBindBufferMemory2KHR(device, static_cast<uint32_t>(infos.size()),
                infos.data()) == VK_SUCCESS);
        } else {
            for (size_t i = 0; i < buffers.size(); ++i)
                REQUIRE(vkBindBufferMemory(device, buffers[i], memory, offsets[i]) == VK_SUCCESS);
        }
        void *data = nullptr;
        REQUIRE(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
        mapped = static_cast<uint8_t *>(data);
        for (size_t i = 0; i < buffers.size(); ++i) {
            model.emplace_back(static_cast<size_t>(sizes[i]));
            fill_random(model.back());
            std::memcpy(mapped + offsets[i], model[i].data(), model[i].size());
        }
        flush();
    }
    // Compare every byte of every buffer with the model.
    bool matches(const char *what)
    {
        bool ok = true;
        invalidate();
        for (size_t i = 0; i < buffers.size(); ++i) {
            const size_t at = first_difference(mapped + offsets[i], model[i].data(), model[i].size());
            if (at != model[i].size()) {
                std::printf("%s: buffer %zu differs at byte %zu: got %02x want %02x\n",
                    what, i, at, mapped[offsets[i] + at], model[i][at]);
                ok = false;
            }
        }
        return ok;
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyBuffer); DEVICE_FN(vkFreeMemory);
        for (VkBuffer buffer : buffers) vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
        *this = Pool{};
    }
    // Model operations mirror the recorded commands. No test reads a range
    // that a later command of the same submission writes for the first time.
    void model_copy(size_t source, size_t destination, const std::vector<VkBufferCopy> &regions)
    {
        for (const auto &region : regions) {
            std::memmove(model[destination].data() + region.dstOffset,
                model[source].data() + region.srcOffset, static_cast<size_t>(region.size));
            written.push_back({destination, region.dstOffset, region.size});
        }
    }
    void model_fill(size_t buffer, VkDeviceSize offset, VkDeviceSize size, uint32_t value)
    {
        if (size == VK_WHOLE_SIZE) size = (sizes[buffer] - offset) & ~VkDeviceSize{3};
        for (VkDeviceSize i = 0; i < size; i += 4)
            std::memcpy(model[buffer].data() + offset + i, &value, 4);
        written.push_back({buffer, offset, size});
    }
    void model_update(size_t buffer, VkDeviceSize offset, const void *data, size_t size)
    {
        std::memcpy(model[buffer].data() + offset, data, size);
        written.push_back({buffer, offset, size});
    }
};

struct Commands {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer buffers[3]{};
    VkFence fence = VK_NULL_HANDLE;
    void create()
    {
        DEVICE_FN(vkCreateCommandPool); DEVICE_FN(vkAllocateCommandBuffers);
        DEVICE_FN(vkCreateFence);
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        REQUIRE(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.commandBufferCount = 3;
        REQUIRE(vkAllocateCommandBuffers(device, &info, buffers) == VK_SUCCESS);
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    }
    void begin(unsigned index = 0)
    {
        DEVICE_FN(vkBeginCommandBuffer); DEVICE_FN(vkResetCommandBuffer);
        REQUIRE(vkResetCommandBuffer(buffers[index], 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        REQUIRE(vkBeginCommandBuffer(buffers[index], &info) == VK_SUCCESS);
        // Order after host writes and after earlier submissions' transfers.
        dependency(index, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    void dependency(unsigned index, VkPipelineStageFlags from, VkAccessFlags made_available,
        VkPipelineStageFlags to, VkAccessFlags made_visible)
    {
        DEVICE_FN(vkCmdPipelineBarrier);
        VkMemoryBarrier memory_barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory_barrier.srcAccessMask = made_available;
        memory_barrier.dstAccessMask = made_visible;
        vkCmdPipelineBarrier(buffers[index], from, to, 0, 1, &memory_barrier, 0, nullptr,
            0, nullptr);
    }
    void barrier(unsigned index = 0)
    {
        DEVICE_FN(vkCmdPipelineBarrier);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(buffers[index], VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    void end(unsigned index = 0)
    {
        DEVICE_FN(vkEndCommandBuffer);
        // Device-to-host dependency for the readback after the fence. A fence
        // wait alone does not make writes available to the host domain.
        dependency(index, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT);
        REQUIRE(vkEndCommandBuffer(buffers[index]) == VK_SUCCESS);
    }
    bool run(Pool &target, unsigned first = 0, unsigned count = 1)
    {
        target.seed_mismatch();
        DEVICE_FN(vkQueueSubmit); DEVICE_FN(vkWaitForFences); DEVICE_FN(vkResetFences);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = count;
        submit.pCommandBuffers = buffers + first;
        VkResult result = vkQueueSubmit(queue, 1, &submit, fence);
        if (result == VK_SUCCESS)
            result = vkWaitForFences(device, 1, &fence, VK_TRUE, 30000000000ull);
        if (result != VK_SUCCESS) { std::printf("submit/wait result=%d\n", result); return false; }
        return vkResetFences(device, 1, &fence) == VK_SUCCESS;
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkDestroyFence);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, pool, nullptr);
    }
};

static void test_copy_buffer()
{
    begin_section("copy-buffer");
    DEVICE_FN(vkCmdCopyBuffer);
    REQUIRE(vkCmdCopyBuffer != nullptr);
    Commands commands;
    commands.create();
    Pool pool;
    pool.create({8u << 20, 8u << 20, 300001}, false);
    REQUIRE(pool.matches("initial"));

    // Byte-granular offsets and sizes around the 65280-byte packet limit and
    // the 64/128-byte surface alignments.
    const VkDeviceSize sizes[] = {1, 2, 3, 4, 5, 63, 64, 65, 127, 128, 129, 255, 4095, 4096,
        4097, 65279, 65280, 65281, 65407, 65408, 65472, 65535, 65536, 65537, 200000};
    std::vector<VkBufferCopy> regions;
    VkDeviceSize destination = 3;
    VkDeviceSize source = 1;
    for (const VkDeviceSize size : sizes) {
        regions.push_back({source, destination, size});
        source += size + 61;
        destination += size + 7; // guard gap that must stay untouched
    }
    commands.begin();
    vkCmdCopyBuffer(commands.buffers[0], pool.buffers[0], pool.buffers[1],
        static_cast<uint32_t>(regions.size()), regions.data());
    commands.end();
    pool.model_copy(0, 1, regions);
    CHECK(commands.run(pool));
    CHECK(pool.matches("unaligned regions"));

    // One whole 8 MiB copy.
    const std::vector<VkBufferCopy> whole{{0, 0, 8u << 20}};
    commands.begin();
    vkCmdCopyBuffer(commands.buffers[0], pool.buffers[1], pool.buffers[0], 1, whole.data());
    commands.end();
    pool.model_copy(1, 0, whole);
    LARGE_INTEGER start{}, stop{}, frequency{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    CHECK(commands.run(pool));
    QueryPerformanceCounter(&stop);
    std::printf("8 MiB copy submit-to-fence %.2f ms\n",
        1000.0 * (stop.QuadPart - start.QuadPart) / frequency.QuadPart);
    CHECK(pool.matches("whole copy"));

    // Non-overlapping ranges within one buffer.
    const std::vector<VkBufferCopy> self{{5, 150007, 100001}};
    commands.begin();
    vkCmdCopyBuffer(commands.buffers[0], pool.buffers[2], pool.buffers[2], 1, self.data());
    commands.end();
    pool.model_copy(2, 2, self);
    CHECK(commands.run(pool));
    CHECK(pool.matches("same buffer"));

    // A chain across barriers, then the same command buffer submitted again.
    const std::vector<VkBufferCopy> first{{100, 9, 70000}}, then{{9, 200000, 70000}};
    commands.begin();
    vkCmdCopyBuffer(commands.buffers[0], pool.buffers[0], pool.buffers[1], 1, first.data());
    commands.barrier();
    vkCmdCopyBuffer(commands.buffers[0], pool.buffers[1], pool.buffers[2], 1, then.data());
    commands.end();
    pool.model_copy(0, 1, first);
    pool.model_copy(1, 2, then);
    CHECK(commands.run(pool));
    CHECK(pool.matches("chained copies"));
    for (auto &byte : pool.model[0]) byte = static_cast<uint8_t>(~byte);
    pool.host_write(0);
    pool.model_copy(0, 1, first);
    pool.model_copy(1, 2, then);
    CHECK(commands.run(pool));
    CHECK(pool.matches("resubmission sees new host writes"));

    // 200 random disjoint regions.
    std::vector<VkBufferCopy> scattered;
    for (uint32_t i = 0; i < 200; ++i) {
        const VkDeviceSize slot = (8u << 20) / 200;
        const VkDeviceSize size = 1 + next_random() % 9000;
        scattered.push_back({next_random() % ((8u << 20) - size),
            i * slot + next_random() % (slot - size), size});
    }
    commands.begin();
    vkCmdCopyBuffer(commands.buffers[0], pool.buffers[0], pool.buffers[1],
        static_cast<uint32_t>(scattered.size()), scattered.data());
    commands.end();
    pool.model_copy(0, 1, scattered);
    CHECK(commands.run(pool));
    CHECK(pool.matches("scattered"));
    pool.destroy();
    commands.destroy();
    end_section("vkCmdCopyBuffer");
}

// Packets that need at most 64 bytes of surface pitch. On a miniport that
// emits a 64-byte pitch, the first of these raises Xid 69 and bugchecks.
static void test_narrow_packets()
{
    begin_section("narrow-packets");
    DEVICE_FN(vkCmdCopyBuffer); DEVICE_FN(vkCmdFillBuffer); DEVICE_FN(vkCmdUpdateBuffer);
    Commands commands;
    commands.create();
    Pool pool;
    pool.create({8192, 8192}, false);
    const VkBufferCopy shapes[] = {{0, 0, 64}, {0, 0, 1}, {1, 3, 1}, {63, 5, 1}, {64, 64, 4},
        {0, 0, 16}, {60, 124, 4}, {65, 193, 63}, {127, 255, 1}, {96, 32, 32}, {0, 0, 128},
        {127, 127, 129}, {0, 0, 192}};
    for (const VkBufferCopy &shape : shapes) {
        const std::vector<VkBufferCopy> region{shape};
        commands.begin();
        vkCmdCopyBuffer(commands.buffers[0], pool.buffers[0], pool.buffers[1], 1, region.data());
        commands.end();
        pool.model_copy(0, 1, region);
        CHECK(commands.run(pool));
        CHECK(pool.matches("narrow copy"));
    }
    for (const VkDeviceSize offset : {VkDeviceSize{0}, VkDeviceSize{60}, VkDeviceSize{64},
             VkDeviceSize{4092}}) {
        const uint32_t word = next_random();
        commands.begin();
        vkCmdFillBuffer(commands.buffers[0], pool.buffers[1], offset, 4, word);
        commands.barrier();
        vkCmdUpdateBuffer(commands.buffers[0], pool.buffers[0], offset, 4, &word);
        commands.end();
        pool.model_fill(1, offset, 4, word);
        pool.model_update(0, offset, &word, 4);
        CHECK(commands.run(pool));
        CHECK(pool.matches("narrow fill and update"));
    }
    pool.destroy();
    commands.destroy();
    end_section("vkCmdCopyBuffer vkCmdFillBuffer vkCmdUpdateBuffer (<=64-byte surfaces)");
}

// Copy shapes reported to fault on miniport 2026.11.27.357, and copies that
// end exactly at the end of a page-sized allocation, where the 128-byte surface
// must not extend past the backing. One region per submission.
static void test_boundaries()
{
    begin_section("boundaries");
    DEVICE_FN(vkCmdCopyBuffer); DEVICE_FN(vkCmdFillBuffer); DEVICE_FN(vkCmdUpdateBuffer);
    constexpr VkDeviceSize bytes = 32 * 4096;
    Commands commands;
    commands.create();
    Pool pool;
    pool.create({bytes, bytes}, false);
    unsigned submissions = 0, passed = 0;
    auto copy = [&](VkDeviceSize source, VkDeviceSize destination, VkDeviceSize size) {
        const std::vector<VkBufferCopy> region{{source, destination, size}};
        commands.begin();
        vkCmdCopyBuffer(commands.buffers[0], pool.buffers[0], pool.buffers[1], 1, region.data());
        commands.end();
        pool.model_copy(0, 1, region);
        ++submissions;
        const bool ok = commands.run(pool) && pool.matches("boundary copy");
        if (!ok) std::printf("failed boundary copy src=%llu dst=%llu bytes=%llu\n",
            static_cast<unsigned long long>(source),
            static_cast<unsigned long long>(destination),
            static_cast<unsigned long long>(size));
        passed += ok;
        CHECK(ok);
    };
    // Lane G01's cases: 16320 bytes from offset 0, 192 bytes at offsets 4096,
    // and 64 KiB.
    copy(0, 0, 16320);
    copy(4096, 4096, 192);
    copy(4096, 0, 192);
    copy(0, 4096, 192);
    copy(0, 0, 65536);
    // Sizes at the old 65472-byte packet limit.
    copy(0, 0, 65472);
    copy(63, 5, 65472);
    // Ending exactly at the end of both allocations.
    copy(bytes - 16320, bytes - 16320, 16320);
    copy(bytes - 65536, bytes - 65536, 65536);
    copy(bytes - 64, 0, 64);
    copy(0, bytes - 64, 64);
    copy(0, bytes - 192, 192);
    // Every start alignment, in the last page, running to the exact end.
    for (VkDeviceSize align = 0; align < 128; ++align) {
        const VkDeviceSize size = 128 - align;
        copy(bytes - size, bytes - 4096 + align, size);
        copy(4096 + align, bytes - size, size);
    }
    // Four-byte fill and update on the last word.
    const uint32_t word = next_random();
    commands.begin();
    vkCmdFillBuffer(commands.buffers[0], pool.buffers[1], bytes - 4, 4, word);
    vkCmdUpdateBuffer(commands.buffers[0], pool.buffers[0], bytes - 4, 4, &word);
    commands.end();
    pool.model_fill(1, bytes - 4, 4, word);
    pool.model_update(0, bytes - 4, &word, 4);
    ++submissions;
    const bool ok = commands.run(pool) && pool.matches("last word fill and update");
    passed += ok;
    CHECK(ok);
    std::printf("boundary submissions=%u passed=%u\n", submissions, passed);
    pool.destroy();
    commands.destroy();
    end_section("vkCmdCopyBuffer vkCmdFillBuffer vkCmdUpdateBuffer "
        "(formerly faulting shapes and exact end of allocation)");
}

static void test_fill_and_update()
{
    begin_section("fill-buffer");
    DEVICE_FN(vkCmdFillBuffer); DEVICE_FN(vkCmdUpdateBuffer); DEVICE_FN(vkCmdCopyBuffer);
    REQUIRE(vkCmdFillBuffer && vkCmdUpdateBuffer);
    Commands commands;
    commands.create();
    Pool pool;
    pool.create({3u << 20, 65536 + 4096, 10003}, true);
    commands.begin();
    const struct { VkDeviceSize offset, size; uint32_t value; } fills[] = {
        {0, 4, 0x01020304u}, {8, 65276, 0xdeadbeefu}, {65480, 65280, 0u},
        {131072, 65476, 0xffffffffu}, {262144, 2u << 20, 0x80000001u}};
    for (const auto &fill : fills) {
        vkCmdFillBuffer(commands.buffers[0], pool.buffers[0], fill.offset, fill.size, fill.value);
        pool.model_fill(0, fill.offset, fill.size, fill.value);
    }
    // WHOLE_SIZE rounds down to a multiple of four: the last bytes survive.
    vkCmdFillBuffer(commands.buffers[0], pool.buffers[2], 4, VK_WHOLE_SIZE, 0x55aa55aau);
    pool.model_fill(2, 4, VK_WHOLE_SIZE, 0x55aa55aau);
    commands.end();
    CHECK(commands.run(pool));
    CHECK(pool.matches("fill"));
    // A later fill of the same range wins.
    commands.begin();
    vkCmdFillBuffer(commands.buffers[0], pool.buffers[1], 0, VK_WHOLE_SIZE, 0x11111111u);
    commands.barrier();
    vkCmdFillBuffer(commands.buffers[0], pool.buffers[1], 4096, 8192, 0x22222222u);
    commands.end();
    pool.model_fill(1, 0, VK_WHOLE_SIZE, 0x11111111u);
    pool.model_fill(1, 4096, 8192, 0x22222222u);
    CHECK(commands.run(pool));
    CHECK(pool.matches("ordered fills"));
    end_section("vkCmdFillBuffer");

    begin_section("update-buffer");
    std::vector<uint8_t> data(65536);
    fill_random(data);
    commands.begin();
    vkCmdUpdateBuffer(commands.buffers[0], pool.buffers[1], 4096, 65536, data.data());
    pool.model_update(1, 4096, data.data(), 65536);
    vkCmdUpdateBuffer(commands.buffers[0], pool.buffers[0], 20, 4, data.data() + 100);
    pool.model_update(0, 20, data.data() + 100, 4);
    vkCmdUpdateBuffer(commands.buffers[0], pool.buffers[2], 9996, 4, data.data() + 8);
    pool.model_update(2, 9996, data.data() + 8, 4);
    vkCmdUpdateBuffer(commands.buffers[0], pool.buffers[0], 1000000, 65532, data.data() + 4);
    pool.model_update(0, 1000000, data.data() + 4, 65532);
    commands.end();
    // The data is captured at record time.
    for (auto &byte : data) byte = 0xee;
    CHECK(commands.run(pool));
    CHECK(pool.matches("update"));
    end_section("vkCmdUpdateBuffer");

    begin_section("mixed-submission");
    // Three command buffers in one submit: fill, update, then copy the result.
    const uint32_t words[4] = {1, 2, 3, 4};
    commands.begin(0);
    vkCmdFillBuffer(commands.buffers[0], pool.buffers[1], 0, 4096, 0xabababab);
    commands.barrier(0);
    commands.end(0);
    commands.begin(1);
    vkCmdUpdateBuffer(commands.buffers[1], pool.buffers[1], 128, sizeof(words), words);
    commands.barrier(1);
    commands.end(1);
    commands.begin(2);
    const std::vector<VkBufferCopy> region{{0, 2u << 20, 4096}};
    vkCmdCopyBuffer(commands.buffers[2], pool.buffers[1], pool.buffers[0], 1, region.data());
    commands.end(2);
    pool.model_fill(1, 0, 4096, 0xabababab);
    pool.model_update(1, 128, words, sizeof(words));
    pool.model_copy(1, 0, region);
    CHECK(commands.run(pool, 0, 3));
    CHECK(pool.matches("three command buffers"));
    DEVICE_FN(vkQueueWaitIdle); DEVICE_FN(vkDeviceWaitIdle);
    CHECK(vkQueueWaitIdle(queue) == VK_SUCCESS);
    CHECK(vkDeviceWaitIdle(device) == VK_SUCCESS);
    pool.destroy();
    commands.destroy();
    end_section("vkCmdFillBuffer + vkCmdUpdateBuffer + vkCmdCopyBuffer ordering");
}

// Diagnostic: one region per submission, smallest geometry first, each result
// written through to <log> so the failing shape survives a guest crash. With an
// ICD whose packet limit is at least the case size, each case is one packet.
static int probe_copy_shapes(const char *log_path, int case_count, char **cases)
{
    HANDLE log = CreateFileA(log_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
        FILE_FLAG_WRITE_THROUGH, nullptr);
    REQUIRE(log != INVALID_HANDLE_VALUE);
    auto note = [log](const char *text) {
        DWORD written = 0;
        std::puts(text);
        std::fflush(stdout);
        WriteFile(log, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
        WriteFile(log, "\r\n", 2, &written, nullptr);
        FlushFileBuffers(log);
    };
    DEVICE_FN(vkCmdCopyBuffer);
    Commands commands;
    commands.create();
    Pool pool;
    pool.create({1u << 20, 1u << 20}, false);
    for (int i = 0; i < case_count; ++i) {
        unsigned bytes = 0, source = 0, destination = 0;
        if (std::sscanf(cases[i], "%u:%u:%u", &bytes, &source, &destination) != 3) return 2;
        char line[160];
        std::snprintf(line, sizeof(line), "start bytes=%u src=%u dst=%u", bytes, source, destination);
        note(line);
        const std::vector<VkBufferCopy> region{{source, destination, bytes}};
        commands.begin();
        vkCmdCopyBuffer(commands.buffers[0], pool.buffers[0], pool.buffers[1], 1, region.data());
        commands.end();
        pool.model_copy(0, 1, region);
        const bool submitted = commands.run(pool);
        const bool same = submitted && pool.matches("probe");
        std::snprintf(line, sizeof(line), "%s bytes=%u src=%u dst=%u", same ? "pass" :
            (submitted ? "MISMATCH" : "SUBMIT-FAILED"), bytes, source, destination);
        note(line);
        if (!same) return 1;
    }
    note("probe complete");
    CloseHandle(log);
    return 0;
}

static void test_bind_and_churn()
{
    begin_section("bind2-and-churn");
    DEVICE_FN(vkCmdCopyBuffer);
    // Repeated allocate/bind(2)/copy/free exercises residency and teardown.
    for (uint32_t pass = 0; pass < 24; ++pass) {
        Commands commands;
        commands.create();
        Pool pool;
        const VkDeviceSize size = 1 + next_random() % (1u << 18);
        pool.create({size, size, size, size}, (pass & 1) != 0);
        const std::vector<VkBufferCopy> region{{0, 0, size}};
        commands.begin();
        for (size_t i = 0; i + 1 < pool.buffers.size(); ++i) {
            vkCmdCopyBuffer(commands.buffers[0], pool.buffers[i], pool.buffers[i + 1], 1,
                region.data());
            commands.barrier();
            pool.model_copy(i, i + 1, region);
        }
        commands.end();
        CHECK(commands.run(pool));
        CHECK(pool.matches("churn"));
        pool.destroy();
        commands.destroy();
    }
    end_section("vkBindBufferMemory2KHR vkBindBufferMemory");
}

#ifdef OSVGPU_TEST_FAKE_KMT
// Malformed or invalid input, fixture only. These calls break valid usage (the
// broken rule is named at each one), so they are regression checks of this
// driver only. They are not evidence that any command works and no claim rests
// on them.
static void test_robustness()
{
    begin_section("robustness");
    std::puts("--- robustness: invalid input from here on; counted separately, "
        "no conformance or per-command claim ---");
    INSTANCE_FN(vkGetPhysicalDeviceMemoryProperties2KHR);
    DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkDestroyBuffer); DEVICE_FN(vkFreeMemory);
    DEVICE_FN(vkGetBufferMemoryRequirements2KHR); DEVICE_FN(vkAllocateMemory);
    DEVICE_FN(vkGetDeviceMemoryCommitment);
    // VUID-*-pNext-pNext: VkApplicationInfo extends neither query.
    VkPhysicalDeviceMemoryProperties2 properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    VkBaseOutStructure wrong_out{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
    properties.pNext = &wrong_out;
    vkGetPhysicalDeviceMemoryProperties2KHR(physical, &properties);
    ROBUST(properties.pNext == &wrong_out && !wrong_out.pNext &&
        wrong_out.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
    ROBUST(properties.memoryProperties.memoryTypeCount == memory_properties.memoryTypeCount);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 4096;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    ROBUST(vkCreateBuffer(device, &info, nullptr, &buffer) == VK_SUCCESS);
    if (buffer) {
        VkBufferMemoryRequirementsInfo2 query{
            VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2};
        query.buffer = buffer;
        const VkBaseInStructure wrong_in{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        query.pNext = &wrong_in;
        VkMemoryRequirements2 out{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
        vkGetBufferMemoryRequirements2KHR(device, &query, &out);
        ROBUST(out.memoryRequirements.size >= 4096);
        vkDestroyBuffer(device, buffer, nullptr);
    }
    // VUID-VkBufferCreateInfo-pNext-pNext: an unknown structure type.
    const VkBaseInStructure unknown{static_cast<VkStructureType>(0x7ffe0000), nullptr};
    info.pNext = &unknown;
    buffer = VK_NULL_HANDLE;
    ROBUST(vkCreateBuffer(device, &info, nullptr, &buffer) == VK_SUCCESS);
    vkDestroyBuffer(device, buffer, nullptr);
    // A dedicated-allocation structure without its extension.
    const VkMemoryDedicatedAllocateInfo dedicated{
        VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    VkDeviceMemory memory = allocate(4096, &dedicated);
    ROBUST(memory != VK_NULL_HANDLE);
    // VUID-vkGetDeviceMemoryCommitment-memory-00690: not lazily allocated.
    if (memory && vkGetDeviceMemoryCommitment) {
        VkDeviceSize committed = ~VkDeviceSize{0};
        vkGetDeviceMemoryCommitment(device, memory, &committed);
        ROBUST(committed == 0);
    }
    vkFreeMemory(device, memory, nullptr);
    // VUID-vkAllocateMemory-pAllocateInfo-01713: larger than the heap.
    VkMemoryAllocateInfo oversized{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    oversized.allocationSize = memory_properties.memoryHeaps[
        memory_properties.memoryTypes[host_type].heapIndex].size + 1;
    oversized.memoryTypeIndex = host_type;
    memory = VK_NULL_HANDLE;
    ROBUST(vkAllocateMemory(device, &oversized, nullptr, &memory) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY);
    ROBUST(memory == VK_NULL_HANDLE);
    end_section("invalid-input behaviour only");
}
#endif

// ---- VK_EXT_memory_budget ------------------------------------------------
// The budget of the one heap and the bytes this process holds in it.
struct budget_reading { VkDeviceSize budget, usage; };
static budget_reading read_budget()
{
    INSTANCE_FN(vkGetPhysicalDeviceMemoryProperties2KHR);
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    std::memset(budget.heapBudget, 0xee, sizeof(budget.heapBudget));
    std::memset(budget.heapUsage, 0xee, sizeof(budget.heapUsage));
    VkPhysicalDeviceMemoryProperties2 properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
    vkGetPhysicalDeviceMemoryProperties2KHR(physical, &properties);
    CHECK(properties.pNext == &budget && !budget.pNext &&
        budget.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
    const uint32_t heaps = properties.memoryProperties.memoryHeapCount;
    CHECK(heaps == memory_properties.memoryHeapCount && heaps == 1);
    CHECK(budget.heapBudget[0] > 0 &&
        budget.heapBudget[0] <= properties.memoryProperties.memoryHeaps[0].size);
    bool zero = true;
    for (uint32_t i = heaps; i < VK_MAX_MEMORY_HEAPS; ++i)
        zero &= !budget.heapBudget[i] && !budget.heapUsage[i];
    CHECK(zero);
    return {budget.heapBudget[0], budget.heapUsage[0]};
}

static void test_memory_budget()
{
    begin_section("memory-budget");
    DEVICE_FN(vkFreeMemory);
    const budget_reading start = read_budget();
    CHECK(start.usage < memory_properties.memoryHeaps[0].size);
    // Each allocation adds at least its size, and at most its size rounded up to
    // a 64 KiB granule, and freeing returns exactly to the earlier value.
    const VkDeviceSize sizes[] = {8u << 20, 4097, 1, 3u << 20};
    // They are all held at once.
    REQUIRE(limits.maxMemoryAllocationCount >= 4);
    VkDeviceSize held_bytes = 0;
    for (const VkDeviceSize size : sizes) held_bytes += (size + 65535) & ~VkDeviceSize{65535};
    REQUIRE(held_bytes <= memory_properties.memoryHeaps[
        memory_properties.memoryTypes[host_type].heapIndex].size);
    std::vector<VkDeviceMemory> held;
    std::vector<VkDeviceSize> after{start.usage};
    for (const VkDeviceSize size : sizes) {
        held.push_back(allocate(size));
        REQUIRE(held.back());
        const budget_reading now = read_budget();
        const VkDeviceSize added = now.usage - after.back();
        CHECK(now.usage >= after.back() && added >= size && added <= ((size + 65535) & ~VkDeviceSize{65535}));
        std::printf("budget=%llu usage=%llu after allocating %llu\n",
            static_cast<unsigned long long>(now.budget),
            static_cast<unsigned long long>(now.usage), static_cast<unsigned long long>(size));
        after.push_back(now.usage);
    }
#ifdef OSVGPU_TEST_FAKE_KMT
    // Fixture only: asking for more than the heap breaks
    // VUID-vkAllocateMemory-pAllocateInfo-01713. A refused allocation holds
    // nothing.
    DEVICE_FN(vkAllocateMemory);
    VkMemoryAllocateInfo huge{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    huge.allocationSize = memory_properties.memoryHeaps[0].size + 1;
    huge.memoryTypeIndex = host_type;
    VkDeviceMemory refused = VK_NULL_HANDLE;
    ROBUST(vkAllocateMemory(device, &huge, nullptr, &refused) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    ROBUST(read_budget().usage == after.back());
#endif
    // The usage is the process's: a second device's memory is counted too, and
    // leaves with it.
    const VkDevice first = device;
    const VkDevice other = make_device({});
    REQUIRE(other);
    {
        device = other;
        VkDeviceMemory memory = allocate(1u << 20);
        REQUIRE(memory);
        CHECK(read_budget().usage == after.back() + (1u << 20));
        DEVICE_FN(vkDestroyDevice);
        const auto free_other = reinterpret_cast<PFN_vkFreeMemory>(gdpa(other, "vkFreeMemory"));
        free_other(other, memory, nullptr);
        CHECK(read_budget().usage == after.back());
        vkDestroyDevice(other, nullptr);
        device = first;
    }
    CHECK(read_budget().usage == after.back());
    while (!held.empty()) {
        vkFreeMemory(device, held.back(), nullptr);
        held.pop_back();
        after.pop_back();
        CHECK(read_budget().usage == after.back());
    }
    CHECK(read_budget().usage == start.usage);
    end_section("VK_EXT_memory_budget vkGetPhysicalDeviceMemoryProperties2KHR");
}

// ---- VK_KHR_dedicated_allocation ------------------------------------------
// Fills the structure with values the query must overwrite.
static VkMemoryDedicatedRequirements stale_dedicated(void *next = nullptr)
{
    return {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS, next, 7, 7};
}

static void test_dedicated_allocation()
{
    begin_section("dedicated-allocation");
    DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkDestroyBuffer);
    DEVICE_FN(vkGetBufferMemoryRequirements2KHR); DEVICE_FN(vkBindBufferMemory);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements2KHR); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkFreeMemory); DEVICE_FN(vkMapMemory); DEVICE_FN(vkUnmapMemory);
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImageToBuffer);
    DEVICE_FN(vkCmdPipelineBarrier);
    constexpr uint32_t width = 128, height = 32, bytes = width * height;
    // Two buffer allocations and one image allocation are held at once.
    REQUIRE(limits.maxMemoryAllocationCount >= 3);
    // The exact image this section creates must be supported.
    {
        INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
        VkImageFormatProperties tuple{};
        REQUIRE(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0,
            &tuple) == VK_SUCCESS);
        REQUIRE(limits.maxImageDimension2D >= width && tuple.maxExtent.width >= width &&
            tuple.maxExtent.height >= height && tuple.maxMipLevels >= 1 &&
            tuple.maxArrayLayers >= 1 && (tuple.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    }
    VkBuffer buffers[2]{};
    VkDeviceMemory memories[3]{};
    void *mapped[2]{};
    for (int i = 0; i < 2; ++i) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = bytes;
        info.usage = i ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        REQUIRE(vkCreateBuffer(device, &info, nullptr, &buffers[i]) == VK_SUCCESS);
        VkBufferMemoryRequirementsInfo2 query{
            VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2, nullptr, buffers[i]};
        VkMemoryDedicatedRequirements dedicated = stale_dedicated();
        void *query_chain = &dedicated;
#ifdef OSVGPU_TEST_FAKE_KMT
        // Fixture only (not a legal chain): the second query puts the structure
        // behind one the driver does not know.
        VkBaseOutStructure unknown{static_cast<VkStructureType>(0x7ffffff0),
            reinterpret_cast<VkBaseOutStructure *>(&dedicated)};
        if (i) query_chain = &unknown;
#endif
        VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
            query_chain};
        vkGetBufferMemoryRequirements2KHR(device, &query, &requirements);
        CHECK(dedicated.prefersDedicatedAllocation == VK_FALSE &&
            dedicated.requiresDedicatedAllocation == VK_FALSE);
        CHECK(dedicated.sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS &&
            !dedicated.pNext && requirements.memoryRequirements.size >= bytes);
#ifdef OSVGPU_TEST_FAKE_KMT
        ROBUST(unknown.sType == static_cast<VkStructureType>(0x7ffffff0));
#endif
        REQUIRE(requirements.memoryRequirements.memoryTypeBits & (1u << host_type));
        const VkMemoryDedicatedAllocateInfo owner{
            VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, VK_NULL_HANDLE,
            buffers[i]};
        memories[i] = allocate(requirements.memoryRequirements.size, &owner);
        REQUIRE(memories[i]);
        CHECK(vkBindBufferMemory(device, buffers[i], memories[i], 0) == VK_SUCCESS);
        REQUIRE(vkMapMemory(device, memories[i], 0, VK_WHOLE_SIZE, 0, &mapped[i]) == VK_SUCCESS);
    }
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {width, height, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage image = VK_NULL_HANDLE;
    REQUIRE(vkCreateImage(device, &image_info, nullptr, &image) == VK_SUCCESS);
    VkImageMemoryRequirementsInfo2 image_query{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, nullptr, image};
    VkMemoryDedicatedRequirements dedicated = stale_dedicated();
    VkMemoryRequirements2 image_requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
        &dedicated};
    vkGetImageMemoryRequirements2KHR(device, &image_query, &image_requirements);
    CHECK(dedicated.prefersDedicatedAllocation == VK_FALSE &&
        dedicated.requiresDedicatedAllocation == VK_FALSE);
    REQUIRE(image_requirements.memoryRequirements.memoryTypeBits & (1u << host_type));
    const VkMemoryDedicatedAllocateInfo image_owner{
        VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, image, VK_NULL_HANDLE};
    memories[2] = allocate(image_requirements.memoryRequirements.size, &image_owner);
    REQUIRE(memories[2]);
    CHECK(vkBindImageMemory(device, image, memories[2], 0) == VK_SUCCESS);

    // Bytes through the three dedicated allocations: buffer, image, buffer.
    std::vector<uint8_t> pattern(bytes);
    fill_random(pattern);
    std::memcpy(mapped[0], pattern.data(), bytes);
    std::memset(mapped[1], 0, bytes);
    Commands commands;
    commands.create();
    commands.begin();
    const auto layout = [&](VkAccessFlags from, VkAccessFlags to, VkImageLayout old_layout,
        VkImageLayout new_layout) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = from;
        barrier.dstAccessMask = to;
        barrier.oldLayout = old_layout;
        barrier.newLayout = new_layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commands.buffers[0], VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    };
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    layout(0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_GENERAL);
    vkCmdCopyBufferToImage(commands.buffers[0], buffers[0], image, VK_IMAGE_LAYOUT_GENERAL, 1,
        &region);
    // The image's bytes are written before the next copy reads them.
    layout(VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_GENERAL);
    vkCmdCopyImageToBuffer(commands.buffers[0], image, VK_IMAGE_LAYOUT_GENERAL, buffers[1], 1,
        &region);
    // The host reads these bytes through the mapping after the fence.
    commands.dependency(0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    commands.end();
    {
        DEVICE_FN(vkQueueSubmit); DEVICE_FN(vkWaitForFences);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = commands.buffers;
        REQUIRE(vkQueueSubmit(queue, 1, &submit, commands.fence) == VK_SUCCESS);
        REQUIRE(vkWaitForFences(device, 1, &commands.fence, VK_TRUE, 30000000000ull) ==
            VK_SUCCESS);
    }
    CHECK(first_difference(mapped[1], pattern.data(), bytes) == bytes);
    commands.destroy();
    vkDestroyImage(device, image, nullptr);
    for (int i = 0; i < 2; ++i) {
        vkUnmapMemory(device, memories[i]);
        vkDestroyBuffer(device, buffers[i], nullptr);
    }
    for (VkDeviceMemory memory : memories) vkFreeMemory(device, memory, nullptr);

#ifdef OSVGPU_TEST_FAKE_KMT
    // Fixture only, both invalid usage: without the extension the structure is
    // left alone, and the extension without its dependency is refused.
    {
        const VkDevice first = device;
        const VkDevice plain = make_device({VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME});
        REQUIRE(plain);
        device = plain;
        DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkDestroyBuffer);
        DEVICE_FN(vkGetBufferMemoryRequirements2KHR); DEVICE_FN(vkDestroyDevice);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = 4096;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkBuffer buffer = VK_NULL_HANDLE;
        REQUIRE(vkCreateBuffer(device, &info, nullptr, &buffer) == VK_SUCCESS);
        VkBufferMemoryRequirementsInfo2 query{
            VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2, nullptr, buffer};
        VkMemoryDedicatedRequirements untouched = stale_dedicated();
        VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &untouched};
        vkGetBufferMemoryRequirements2KHR(device, &query, &requirements);
        ROBUST(untouched.prefersDedicatedAllocation == 7 &&
            untouched.requiresDedicatedAllocation == 7);
        vkDestroyBuffer(device, buffer, nullptr);
        vkDestroyDevice(device, nullptr);
        device = first;
        ROBUST(make_device({VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME}) == VK_NULL_HANDLE);
    }
#endif
    end_section("VK_KHR_dedicated_allocation vkGetBufferMemoryRequirements2KHR "
        "vkGetImageMemoryRequirements2KHR");
}

int main(int argc, char **argv)
{
#ifndef OSVGPU_TEST_FAKE_KMT
    if (argc != 3 && !(argc > 5 && !std::strcmp(argv[3], "--probe-copy"))) {
        std::fputs("usage: test_vulkan_memory.exe <vulkan-1.dll> <icd.dll> "
            "[--probe-copy <log> <bytes:src:dst>...]\n", stderr);
        return 2;
    }
#endif
    create_instance_and_pick(argc > 1 ? argv[1] : nullptr, argc > 2 ? argv[2] : nullptr);
    test_memory_properties();
    create_test_device();
    if (argc > 5 && !std::strcmp(argv[3], "--probe-copy"))
        return probe_copy_shapes(argv[4], argc - 5, argv + 5);
    test_device_memory();
    test_map_memory2();
    test_buffer_objects();
    test_narrow_packets();
    test_boundaries();
    test_copy_buffer();
    test_fill_and_update();
    test_bind_and_churn();
    test_memory_budget();
    test_dedicated_allocation();
#ifdef OSVGPU_TEST_FAKE_KMT
    test_robustness();
#endif
    DEVICE_FN(vkDestroyDevice);
    vkDestroyDevice(device, nullptr);
    INSTANCE_FN(vkDestroyInstance);
    vkDestroyInstance(instance, nullptr);
#ifdef OSVGPU_TEST_FAKE_KMT
    begin_section("fake-kmt");
    std::printf("renders=%lu rejected=%lu faults=%lu live_allocations=%lu "
        "largest_packet=%u two_rectangle_packets=%lu\n", osvgpu_fake_kmt::renders,
        osvgpu_fake_kmt::rejected_renders, osvgpu_fake_kmt::faults,
        osvgpu_fake_kmt::live_allocations, osvgpu_fake_kmt::largest_packet,
        osvgpu_fake_kmt::two_rectangle_packets);
    CHECK(!osvgpu_fake_kmt::faults);
    CHECK(osvgpu_fake_kmt::largest_packet <= OSVGPU_VULKAN_COPY_CHUNK_BYTES &&
        !osvgpu_fake_kmt::two_rectangle_packets);
    CHECK(osvgpu_fake_kmt::renders > 100 && !osvgpu_fake_kmt::rejected_renders);
    CHECK(!osvgpu_fake_kmt::live_allocations);
    end_section("all kernel allocations released");
#endif
    std::printf("valid-usage checks=%u failures=%u\n", checks, failures);
    std::printf("robustness (invalid input) checks=%u failures=%u\n", robustness_checks,
        robustness_failures);
    const bool failed = failures || robustness_failures;
    std::printf("RESULT %s\n", failed ? "fail" : "pass");
    return failed ? 1 : 0;
}
