// SPDX-License-Identifier: MIT
// Debug-utils naming walks the device's object lists. This check names objects
// while other threads create and destroy command pools, command buffers and
// bound images on the same device. Every thread touches only objects it owns,
// as the external synchronization rules require, so any failure is the
// driver's.
//
// It has two phases.
//
// Lifetime phase: threads churn pools, command buffers and bound images while
// others name long-lived objects. Released storage stays decommitted, so a walk
// that reaches a released object faults, and each thread names what it has just
// created.
//
// Storm phase: threads create and destroy pools and buffers back to back with a
// cheap allocator, to make list writers collide. A collision loses an entry or
// brings a released one back: naming a live object then fails, a lost pool
// cannot be destroyed and is reported as a leak, and a walk over a released
// (poisoned) entry faults. This phase is what catches unsynchronized writers;
// it is statistical, not a proof of their absence.
#pragma once
#include "vulkan_debug_alloc.hpp"

#include <set>
#include <vector>

namespace debug_race_checks {

// Every block gets pages of its own and the address range is never reused.
struct Quarantine {
    CRITICAL_SECTION lock;
    std::set<void *> live;
    VkAllocationCallbacks callbacks{this, allocate, reallocate, release, nullptr, nullptr};
    Quarantine() { InitializeCriticalSection(&lock); }
    ~Quarantine() { DeleteCriticalSection(&lock); }

    static void *VKAPI_CALL allocate(void *user, size_t size, size_t,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<Quarantine *>(user);
        void *memory = VirtualAlloc(nullptr, size ? size : 1, MEM_RESERVE | MEM_COMMIT,
            PAGE_READWRITE);
        if (memory) {
            EnterCriticalSection(&self->lock);
            self->live.insert(memory);
            LeaveCriticalSection(&self->lock);
        }
        return memory;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t, VkSystemAllocationScope)
    {
        return nullptr; // the driver does not resize these objects
    }
    static void VKAPI_CALL release(void *user, void *memory)
    {
        if (!memory) return;
        auto *self = static_cast<Quarantine *>(user);
        EnterCriticalSection(&self->lock);
        WSI_CHECK(self->live.erase(memory) == 1);
        LeaveCriticalSection(&self->lock);
        WSI_CHECK(VirtualFree(memory, 0, MEM_DECOMMIT));
    }
};

// Cheap enough not to hide the list updates: a live count, and poisoned blocks.
struct Counting {
    volatile LONG live = 0;
    VkAllocationCallbacks callbacks{this, allocate, reallocate, release, nullptr, nullptr};

    static void *VKAPI_CALL allocate(void *user, size_t size, size_t, VkSystemAllocationScope)
    {
        auto *memory = static_cast<char *>(_aligned_malloc(size + 64, 64));
        if (!memory) return nullptr;
        std::memcpy(memory, &size, sizeof(size));
        InterlockedIncrement(&static_cast<Counting *>(user)->live);
        return memory + 64;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t, VkSystemAllocationScope)
    {
        return nullptr;
    }
    static void VKAPI_CALL release(void *user, void *memory)
    {
        if (!memory) return;
        char *base = static_cast<char *>(memory) - 64;
        size_t size = 0;
        std::memcpy(&size, base, sizeof(size));
        std::memset(memory, 0xdd, size);
        InterlockedDecrement(&static_cast<Counting *>(user)->live);
        _aligned_free(base);
    }
};

struct Api {
    VkDevice device;
    PFN_vkSetDebugUtilsObjectNameEXT set_name;
    PFN_vkSetDebugUtilsObjectTagEXT set_tag;
    PFN_vkCreateCommandPool create_pool;
    PFN_vkDestroyCommandPool destroy_pool;
    PFN_vkAllocateCommandBuffers allocate_buffers;
    PFN_vkFreeCommandBuffers free_buffers;
    PFN_vkCreateImage create_image;
    PFN_vkDestroyImage destroy_image;
    PFN_vkGetImageMemoryRequirements image_requirements;
    PFN_vkAllocateMemory allocate_memory;
    PFN_vkBindImageMemory bind_image;
    PFN_vkFreeMemory free_memory;
    PFN_vkCreateBuffer create_buffer;
    PFN_vkDestroyBuffer destroy_buffer;
};

template <typename T> inline uint64_t key(T handle)
{
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
}

inline void name_object(const Api &api, VkObjectType type, uint64_t handle)
{
    const VkDebugUtilsObjectNameInfoEXT info{
        VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr, type, handle, "raced"};
    const VkResult result = api.set_name(api.device, &info);
    if (result != VK_SUCCESS) {
        std::printf("FAIL naming a live object of type %d returned %d\n", type, result);
        std::fflush(stdout);
        std::exit(1);
    }
}

inline void tag_object(const Api &api, VkObjectType type, uint64_t handle)
{
    const uint32_t value = 42;
    const VkDebugUtilsObjectTagInfoEXT info{
        VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_TAG_INFO_EXT, nullptr, type, handle, 1,
        sizeof(value), &value};
    WSI_CHECK(api.set_tag(api.device, &info) == VK_SUCCESS);
}

inline VkCommandPool make_pool(const Api &api, const VkAllocationCallbacks *allocator)
{
    const VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
    VkCommandPool pool = VK_NULL_HANDLE;
    WSI_CHECK(api.create_pool(api.device, &info, allocator, &pool) == VK_SUCCESS && pool);
    return pool;
}

inline void make_buffers(const Api &api, VkCommandPool pool, VkCommandBufferLevel level,
    uint32_t count, VkCommandBuffer *out)
{
    const VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, pool, level, count};
    WSI_CHECK(api.allocate_buffers(api.device, &info, out) == VK_SUCCESS);
}

struct Shared {
    Api api;
    Quarantine storage;
    Counting storm;
    volatile LONG running_churn = 0, buffer_writers = 0;
    volatile LONG names = 0, pools = 0, images = 0, storm_pools = 0, storm_buffers = 0,
        storm_images = 0;
};

// A namer owns long-lived objects created before any churn, so they sit at the
// far end of the push-front lists and every lookup walks past the churn.
struct Namer {
    Shared *shared;
    VkCommandPool pool;
    VkCommandBuffer commands;
    VkBuffer buffer; // may be null
};

inline DWORD WINAPI run_namer(void *argument)
{
    const Namer &namer = *static_cast<Namer *>(argument);
    const Api &api = namer.shared->api;
    unsigned rounds = 0;
    while (InterlockedCompareExchange(&namer.shared->running_churn, 0, 0) || rounds < 200) {
        name_object(api, VK_OBJECT_TYPE_COMMAND_BUFFER, key(namer.commands));
        name_object(api, VK_OBJECT_TYPE_COMMAND_POOL, key(namer.pool));
        tag_object(api, VK_OBJECT_TYPE_COMMAND_BUFFER, key(namer.commands));
        if (namer.buffer) name_object(api, VK_OBJECT_TYPE_BUFFER, key(namer.buffer));
        InterlockedIncrement(&namer.shared->names);
        ++rounds;
        // Naming takes the device lock exclusively. Let the churn threads at it,
        // or they spend the run waiting behind the namers.
        SwitchToThread();
    }
    return 0;
}

constexpr unsigned churn_threads = 4, pools_per_thread = 400, images_total = 64;

inline DWORD WINAPI run_pool_churn(void *argument)
{
    Shared &shared = *static_cast<Shared *>(argument);
    const Api &api = shared.api;
    for (unsigned i = 0; i < pools_per_thread; ++i) {
        const VkCommandPool pool = make_pool(api, &shared.storage.callbacks);
        name_object(api, VK_OBJECT_TYPE_COMMAND_POOL, key(pool));
        VkCommandBuffer primary[3]{}, secondary = VK_NULL_HANDLE;
        make_buffers(api, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 3, primary);
        make_buffers(api, pool, VK_COMMAND_BUFFER_LEVEL_SECONDARY, 1, &secondary);
        name_object(api, VK_OBJECT_TYPE_COMMAND_BUFFER, key(primary[0]));
        tag_object(api, VK_OBJECT_TYPE_COMMAND_BUFFER, key(secondary));
        // Freeing a secondary makes the driver scan every pool of the device.
        api.free_buffers(api.device, pool, 1, &secondary);
        api.free_buffers(api.device, pool, 1, &primary[1]);
        name_object(api, VK_OBJECT_TYPE_COMMAND_BUFFER, key(primary[2]));
        api.destroy_pool(api.device, pool, &shared.storage.callbacks);
        InterlockedIncrement(&shared.pools);
    }
    InterlockedDecrement(&shared.running_churn);
    return 0;
}

inline VkImageCreateInfo image_info()
{
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8_UNORM;
    info.extent = {16, 16, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return info;
}

// Binding an image publishes the driver's backing buffer in a list that naming
// a VkBuffer walks.
inline DWORD WINAPI run_image_churn(void *argument)
{
    Shared &shared = *static_cast<Shared *>(argument);
    const Api &api = shared.api;
    const VkImageCreateInfo info = image_info();
    for (unsigned i = 0; i < images_total; ++i) {
        VkImage image = VK_NULL_HANDLE;
        WSI_CHECK(api.create_image(api.device, &info, &shared.storage.callbacks, &image) ==
            VK_SUCCESS);
        VkMemoryRequirements requirements{};
        api.image_requirements(api.device, image, &requirements);
        const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
            requirements.size, 0};
        VkDeviceMemory memory = VK_NULL_HANDLE;
        WSI_CHECK(api.allocate_memory(api.device, &allocation, nullptr, &memory) == VK_SUCCESS);
        WSI_CHECK(api.bind_image(api.device, image, memory, 0) == VK_SUCCESS);
        name_object(api, VK_OBJECT_TYPE_IMAGE, key(image));
        api.destroy_image(api.device, image, &shared.storage.callbacks);
        api.free_memory(api.device, memory, nullptr);
        InterlockedIncrement(&shared.images);
    }
    InterlockedDecrement(&shared.running_churn);
    return 0;
}

constexpr unsigned storm_pool_threads = 6, storm_pool_rounds = 6000;
constexpr unsigned storm_buffer_threads = 2, storm_buffer_rounds = 1500, storm_batch = 4;

// Creates pools back to back, then a secondary buffer whose release scans every
// pool, then destroys them back to back.
inline DWORD WINAPI run_pool_storm(void *argument)
{
    Shared &shared = *static_cast<Shared *>(argument);
    const Api &api = shared.api;
    for (unsigned round = 0; round < storm_pool_rounds; ++round) {
        VkCommandPool pools[storm_batch]{};
        for (auto &pool : pools) pool = make_pool(api, &shared.storm.callbacks);
        if (round % 8 == 0) {
            for (auto pool : pools) name_object(api, VK_OBJECT_TYPE_COMMAND_POOL, key(pool));
        }
        VkCommandBuffer secondary = VK_NULL_HANDLE;
        make_buffers(api, pools[0], VK_COMMAND_BUFFER_LEVEL_SECONDARY, 1, &secondary);
        api.free_buffers(api.device, pools[0], 1, &secondary);
        for (auto pool : pools) api.destroy_pool(api.device, pool, &shared.storm.callbacks);
        InterlockedExchangeAdd(&shared.storm_pools, storm_batch);
    }
    InterlockedDecrement(&shared.running_churn);
    return 0;
}

inline DWORD WINAPI run_buffer_storm(void *argument)
{
    Shared &shared = *static_cast<Shared *>(argument);
    const Api &api = shared.api;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = 256;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    for (unsigned round = 0; round < storm_buffer_rounds; ++round) {
        VkBuffer buffers[storm_batch]{};
        for (auto &buffer : buffers)
            WSI_CHECK(api.create_buffer(api.device, &info, &shared.storm.callbacks, &buffer) ==
                VK_SUCCESS);
        for (auto buffer : buffers) name_object(api, VK_OBJECT_TYPE_BUFFER, key(buffer));
        for (auto buffer : buffers)
            api.destroy_buffer(api.device, buffer, &shared.storm.callbacks);
        InterlockedExchangeAdd(&shared.storm_buffers, storm_batch);
    }
    InterlockedDecrement(&shared.buffer_writers);
    InterlockedDecrement(&shared.running_churn);
    return 0;
}

constexpr DWORD race_watchdog_ms = 180000;

constexpr unsigned storm_image_rounds = 4000;

// Binds fresh images to one allocation as fast as it can while the buffer storm
// runs, so that publications of backing buffers collide with it. A bind creates
// a WDDM allocation, which takes far longer on a real adapter than on the mock,
// so the number of binds is bounded by the storm's duration. Only one thread
// binds at a time: the mocked adapter's allocation callbacks are not
// thread-safe.
inline DWORD WINAPI run_image_storm(void *argument)
{
    Shared &shared = *static_cast<Shared *>(argument);
    const Api &api = shared.api;
    const VkImageCreateInfo info = image_info();
    VkDeviceMemory memory = VK_NULL_HANDLE;
    for (unsigned round = 0; round < storm_image_rounds &&
             InterlockedCompareExchange(&shared.buffer_writers, 0, 0); ++round) {
        VkImage image = VK_NULL_HANDLE;
        WSI_CHECK(api.create_image(api.device, &info, &shared.storm.callbacks, &image) ==
            VK_SUCCESS);
        if (!memory) {
            VkMemoryRequirements requirements{};
            api.image_requirements(api.device, image, &requirements);
            const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                nullptr, requirements.size, 0};
            WSI_CHECK(api.allocate_memory(api.device, &allocation, nullptr, &memory) ==
                VK_SUCCESS);
        }
        WSI_CHECK(api.bind_image(api.device, image, memory, 0) == VK_SUCCESS);
        api.destroy_image(api.device, image, &shared.storm.callbacks);
        InterlockedIncrement(&shared.storm_images);
    }
    api.free_memory(api.device, memory, nullptr);
    InterlockedDecrement(&shared.running_churn);
    return 0;
}

struct Task {
    LPTHREAD_START_ROUTINE run;
    void *argument;
};

inline void run_all(const Shared &shared, const std::vector<Task> &tasks)
{
    std::vector<HANDLE> threads;
    for (const Task &task : tasks)
        threads.push_back(CreateThread(nullptr, 0, task.run, task.argument, CREATE_SUSPENDED,
            nullptr));
    for (HANDLE thread : threads) WSI_CHECK(thread);
    for (HANDLE thread : threads) ResumeThread(thread);
    if (WaitForMultipleObjects(static_cast<DWORD>(threads.size()), threads.data(), TRUE,
            race_watchdog_ms) != WAIT_OBJECT_0) {
        std::printf("FAIL threads still running after %lu s: deadlock, or a walk caught in a "
            "corrupted object list (progress: names=%ld pools=%ld images=%ld storm "
            "pools=%ld buffers=%ld images=%ld)\n", race_watchdog_ms / 1000,
            static_cast<long>(shared.names), static_cast<long>(shared.pools),
            static_cast<long>(shared.images), static_cast<long>(shared.storm_pools),
            static_cast<long>(shared.storm_buffers), static_cast<long>(shared.storm_images));
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    for (HANDLE thread : threads) CloseHandle(thread);
}

// instance needs VK_EXT_debug_utils.
inline void check(PFN_vkGetInstanceProcAddr gipa, VkInstance instance,
    VkPhysicalDevice physical)
{
    WSI_INSTANCE_FN(vkCreateDevice);
    WSI_INSTANCE_FN(vkGetDeviceProcAddr);
    const PFN_vkGetDeviceProcAddr gdpa = vkGetDeviceProcAddr;
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        nullptr, 0, 0, 1, &priority};
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    // The driver's linear images require VK_KHR_maintenance1.
    const char *extension = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &extension;
    wsi_checks::Allocator device_blocks;
    VkDevice device = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateDevice(physical, &info, &device_blocks.callbacks, &device) == VK_SUCCESS);
    WSI_DEVICE_FN(vkDestroyDevice);

    Shared shared;
    Api &api = shared.api;
    api.device = device;
#define RACE_FN(field, name) \
    api.field = reinterpret_cast<PFN_##name>(gdpa(device, #name)); \
    WSI_CHECK(api.field)
    RACE_FN(set_name, vkSetDebugUtilsObjectNameEXT);
    RACE_FN(set_tag, vkSetDebugUtilsObjectTagEXT);
    RACE_FN(create_pool, vkCreateCommandPool);
    RACE_FN(destroy_pool, vkDestroyCommandPool);
    RACE_FN(allocate_buffers, vkAllocateCommandBuffers);
    RACE_FN(free_buffers, vkFreeCommandBuffers);
    RACE_FN(create_image, vkCreateImage);
    RACE_FN(destroy_image, vkDestroyImage);
    RACE_FN(image_requirements, vkGetImageMemoryRequirements);
    RACE_FN(allocate_memory, vkAllocateMemory);
    RACE_FN(bind_image, vkBindImageMemory);
    RACE_FN(free_memory, vkFreeMemory);
    RACE_FN(create_buffer, vkCreateBuffer);
    RACE_FN(destroy_buffer, vkDestroyBuffer);
#undef RACE_FN

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = 256;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    WSI_CHECK(api.create_buffer(device, &buffer_info, nullptr, &buffer) == VK_SUCCESS);
    Namer namers[2]{};
    for (Namer &namer : namers) {
        namer.shared = &shared;
        namer.pool = make_pool(api, &shared.storage.callbacks);
        make_buffers(api, namer.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1, &namer.commands);
    }
    namers[0].buffer = buffer;

    // Lifetime phase.
    shared.running_churn = churn_threads + 1;
    std::vector<Task> tasks{{run_namer, &namers[0]}, {run_namer, &namers[1]},
        {run_image_churn, &shared}};
    for (unsigned i = 0; i < churn_threads; ++i) tasks.push_back({run_pool_churn, &shared});
    ULONGLONG started = GetTickCount64();
    run_all(shared, tasks);
    WSI_CHECK(shared.pools == churn_threads * pools_per_thread &&
        shared.images == images_total && shared.names >= 400);
    std::printf("race lifetime phase: %ld naming rounds, %ld pools, %ld bound images, "
        "%llu ms\n", static_cast<long>(shared.names), static_cast<long>(shared.pools),
        static_cast<long>(shared.images),
        static_cast<unsigned long long>(GetTickCount64() - started));

    // Storm phase; image binding publishes buffers while others create them.
    shared.running_churn = storm_pool_threads + storm_buffer_threads + 1;
    tasks = {{run_image_storm, &shared}};
    for (unsigned i = 0; i < storm_pool_threads; ++i) tasks.push_back({run_pool_storm, &shared});
    for (unsigned i = 0; i < storm_buffer_threads; ++i)
        tasks.push_back({run_buffer_storm, &shared});
    shared.buffer_writers = storm_buffer_threads;
    started = GetTickCount64();
    run_all(shared, tasks);
    WSI_CHECK(shared.storm_pools == storm_pool_threads * storm_pool_rounds * storm_batch &&
        shared.storm_buffers == storm_buffer_threads * storm_buffer_rounds * storm_batch &&
        shared.storm_images >= 1);
    std::printf("race storm phase: %ld pools, %ld buffers, %ld bound images, %llu ms; "
        "storm blocks left=%ld\n", static_cast<long>(shared.storm_pools),
        static_cast<long>(shared.storm_buffers), static_cast<long>(shared.storm_images),
        static_cast<unsigned long long>(GetTickCount64() - started),
        static_cast<long>(shared.storm.live));
    WSI_CHECK(!shared.storm.live);

    for (const Namer &namer : namers) {
        name_object(api, VK_OBJECT_TYPE_COMMAND_BUFFER, key(namer.commands));
        api.destroy_pool(device, namer.pool, &shared.storage.callbacks);
    }
    api.destroy_buffer(device, buffer, nullptr);
    std::printf("storage blocks left after churn=%u\n",
        static_cast<unsigned>(shared.storage.live.size()));
    WSI_CHECK(shared.storage.live.empty());
    vkDestroyDevice(device, &device_blocks.callbacks);
    WSI_CHECK(!device_blocks.live());
    std::puts("PASS concurrent debug-utils naming against object creation and destruction: "
        "no fault, lost object or leak");
}

} // namespace debug_race_checks
