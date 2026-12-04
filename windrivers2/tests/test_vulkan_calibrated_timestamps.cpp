// SPDX-License-Identifier: MIT
// VK_EXT_calibrated_timestamps and VK_KHR_calibrated_timestamps.
//
// Native:  test_vulkan_calibrated_timestamps.exe <vulkan-1.dll> [--only=<group>]
//   The loader's own discovery of the installed driver. The adapter's miniport
//   must be built with OSVGPU_INTERNAL_VULKAN_TIMESTAMP=1.
// Offline: test_vulkan_calibrated_timestamps_fixture.exe
//   The ICD with tests/vulkan_image_fake_kmt.hpp and its controlled "GPU
//   clock". It shows gating, dispatch, argument and result paths, never how
//   two real clocks relate: "correlation" and "concurrent" are native only.
//
// The device domain must be the clock of vkCmdWriteTimestamp, so a calibrated
// device time has to lie between query timestamps taken just before and just
// after it. The reported maximum deviation has to bound the disagreement of
// the two domains between any two samples.
#ifndef OSVGPU_TEST_FAKE_KMT
#include "vulkan_native_probe.hpp"
#endif

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_TEST_FAKE_KMT
#include "vulkan_image_fake_kmt.hpp"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#ifdef OSVGPU_TEST_FAKE_KMT
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

namespace {

std::atomic<unsigned> checks{0}, failures{0};
const char *group = "setup";

#define CHECK(expression) do { ++checks; if (!(expression)) { \
    if (++failures <= 40) std::printf("FAIL [%s] line %d: %s\n", group, __LINE__, \
        #expression); } } while (0)
#ifndef OSVGPU_TEST_FAKE_KMT
void report_fatal()
{
    TerminateProcess(GetCurrentProcess(),
        static_cast<UINT>(vulkan_probe::finish("vulkan checks", 1)));
}
#else
void report_fatal()
{
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
}
#endif
#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\nRESULT fail\n", group, __LINE__, #expression); \
    report_fatal(); } } while (0)

PFN_vkGetInstanceProcAddr gipa;
PFN_vkGetDeviceProcAddr get_device_proc;
VkInstance instance;
VkPhysicalDevice physical;
VkDevice device;
VkQueue queue;
VkCommandPool pool;
VkFence fence;
VkPhysicalDeviceMemoryProperties memory_properties;
PFN_vkGetCalibratedTimestampsEXT get_calibrated;

#define DEVICE_COMMANDS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(CreateFence) X(DestroyFence) \
    X(WaitForFences) X(ResetFences) X(CreateCommandPool) X(DestroyCommandPool) \
    X(AllocateCommandBuffers) X(FreeCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(CmdPipelineBarrier) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(BindBufferMemory) X(AllocateMemory) X(FreeMemory) \
    X(MapMemory) X(CmdCopyBuffer) X(CreateQueryPool) X(DestroyQueryPool) \
    X(GetQueryPoolResults) X(CmdResetQueryPool) X(CmdWriteTimestamp)
#define DECLARE(name) PFN_vk##name vk##name;
DEVICE_COMMANDS(DECLARE)
#undef DECLARE

template <class T> T instance_command(const char *name)
{
    return reinterpret_cast<T>(reinterpret_cast<void *>(gipa(instance, name)));
}

int64_t host_ticks()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

double ticks_to_ns(int64_t ticks)
{
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(ticks) * 1e9 / static_cast<double>(frequency.QuadPart);
}

VkInstance create_instance(bool properties2)
{
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    const char *extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    if (properties2) {
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &extension;
    }
    auto create = reinterpret_cast<PFN_vkCreateInstance>(
        reinterpret_cast<void *>(gipa(VK_NULL_HANDLE, "vkCreateInstance")));
    VkInstance out = VK_NULL_HANDLE;
    REQUIRE(create(&info, nullptr, &out) == VK_SUCCESS);
#ifdef OSVGPU_TEST_FAKE_KMT
    static const osvgpu_vulkan_discovery_backend backend{nullptr,
        osvgpu_fake_kmt::adapter_at, osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out, &backend);
#endif
    return out;
}

VkPhysicalDevice first_physical()
{
    uint32_t count = 1;
    VkPhysicalDevice out = VK_NULL_HANDLE;
    REQUIRE(instance_command<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices")(
        instance, &count, &out) == VK_SUCCESS && count == 1);
    return out;
}

// The spec version the device lists for `name`, or 0.
uint32_t listed_version(const char *name)
{
    auto enumerate = instance_command<PFN_vkEnumerateDeviceExtensionProperties>(
        "vkEnumerateDeviceExtensionProperties");
    uint32_t count = 0;
    REQUIRE(enumerate(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    REQUIRE(enumerate(physical, nullptr, &count, list.data()) == VK_SUCCESS);
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) return item.specVersion;
    return 0;
}

// The first host-visible, host-coherent memory type the requirements allow: the
// concurrent group maps its buffers and reads them without invalidation.
uint32_t select_type(const VkMemoryRequirements &needs)
{
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = 0;
    while (type < memory_properties.memoryTypeCount &&
        (!(needs.memoryTypeBits & (1u << type)) ||
         (memory_properties.memoryTypes[type].propertyFlags & wanted) != wanted))
        ++type;
    REQUIRE(type < memory_properties.memoryTypeCount);
    return type;
}

VkResult open_device(const std::vector<const char *> &extensions, VkDevice *out)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    return instance_command<PFN_vkCreateDevice>("vkCreateDevice")(physical, &info,
        nullptr, out);
}

void test_extensions()
{
    // The extensions depend on VK_KHR_get_physical_device_properties2.
    instance = create_instance(false);
    physical = first_physical();
    CHECK(listed_version(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == 0);
    CHECK(listed_version(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == 0);
    instance_command<PFN_vkDestroyInstance>("vkDestroyInstance")(instance, nullptr);

    instance = create_instance(true);
#ifdef OSVGPU_TEST_FAKE_KMT
    // A loader asks the driver for physical-device commands before it
    // enumerates any physical device.
    for (const char *name : {"vkGetPhysicalDeviceCalibrateableTimeDomainsEXT",
            "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR"})
        CHECK(vk_icdGetPhysicalDeviceProcAddr(instance, name) != nullptr);
#endif
    physical = first_physical();
    CHECK(listed_version(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) ==
        VK_EXT_CALIBRATED_TIMESTAMPS_SPEC_VERSION);
    CHECK(listed_version(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) ==
        VK_KHR_CALIBRATED_TIMESTAMPS_SPEC_VERSION);
    get_device_proc = instance_command<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
    // Each device command resolves only with its own extension enabled.
    const struct { std::vector<const char *> enabled; bool ext, khr; } cases[] = {
        {{}, false, false},
        {{VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME}, true, false},
        {{VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME}, false, true},
        {{VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME,
            VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME}, true, true},
    };
    for (const auto &item : cases) {
        VkDevice probe = VK_NULL_HANDLE;
        REQUIRE(open_device(item.enabled, &probe) == VK_SUCCESS);
        CHECK((get_device_proc(probe, "vkGetCalibratedTimestampsEXT") != nullptr) == item.ext);
        CHECK((get_device_proc(probe, "vkGetCalibratedTimestampsKHR") != nullptr) == item.khr);
        reinterpret_cast<PFN_vkDestroyDevice>(reinterpret_cast<void *>(
            get_device_proc(probe, "vkDestroyDevice")))(probe, nullptr);
    }
}

void test_time_domains()
{
    for (const char *name : {"vkGetPhysicalDeviceCalibrateableTimeDomainsEXT",
            "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR"}) {
        auto query = instance_command<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT>(name);
        REQUIRE(query);
        uint32_t count = 99;
        CHECK(query(physical, &count, nullptr) == VK_SUCCESS && count == 2);
        VkTimeDomainEXT domains[4] = {};
        count = 1;
        CHECK(query(physical, &count, domains) == VK_INCOMPLETE && count == 1);
        count = 4;
        CHECK(query(physical, &count, domains) == VK_SUCCESS && count == 2);
        bool device_domain = false, counter = false;
        for (uint32_t i = 0; i < count; ++i) {
            if (domains[i] == VK_TIME_DOMAIN_DEVICE_EXT) device_domain = true;
            if (domains[i] == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT) counter = true;
        }
        CHECK(device_domain && counter);
    }
}

struct Sample {
    uint64_t device_time, counter, deviation;
    int64_t before, after; // the application's counter around the call
};

const VkCalibratedTimestampInfoEXT both_domains[2] = {
    {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_DEVICE_EXT},
    {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr,
        VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT},
};

Sample calibrate(PFN_vkGetCalibratedTimestampsEXT command)
{
    Sample out{};
    uint64_t values[2] = {0, 0};
    out.before = host_ticks();
    REQUIRE(command(device, 2, both_domains, values, &out.deviation) == VK_SUCCESS);
    out.after = host_ticks();
    out.device_time = values[0];
    out.counter = values[1];
    return out;
}

void check_sample(const Sample &s)
{
    // The counter value was read during the call, and the deviation covers no
    // more than the call and one step of the device timer.
    CHECK(s.counter >= static_cast<uint64_t>(s.before) &&
        s.counter <= static_cast<uint64_t>(s.after));
    CHECK(s.deviation >= 1 &&
        static_cast<double>(s.deviation) <= ticks_to_ns(s.after - s.before) + 100 + 32);
}

VkCommandBuffer new_commands()
{
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = pool;
    info.commandBufferCount = 1;
    VkCommandBuffer out = VK_NULL_HANDLE;
    REQUIRE(vkAllocateCommandBuffers(device, &info, &out) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    REQUIRE(vkBeginCommandBuffer(out, &begin) == VK_SUCCESS);
    return out;
}

void submit(VkCommandBuffer commands)
{
    REQUIRE(vkEndCommandBuffer(commands) == VK_SUCCESS);
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &commands;
    REQUIRE(vkQueueSubmit(queue, 1, &info, fence) == VK_SUCCESS);
    REQUIRE(vkWaitForFences(device, 1, &fence, VK_TRUE, 20000000000ull) == VK_SUCCESS);
    REQUIRE(vkResetFences(device, 1, &fence) == VK_SUCCESS);
    vkFreeCommandBuffers(device, pool, 1, &commands);
}

uint64_t query_timestamp(VkQueryPool queries)
{
    VkCommandBuffer commands = new_commands();
    vkCmdResetQueryPool(commands, queries, 0, 1);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
    submit(commands);
    uint64_t value = 0;
    REQUIRE(vkGetQueryPoolResults(device, queries, 0, 1, sizeof(value), &value, 8,
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS);
    return value;
}

VkQueryPool make_timestamps()
{
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = 1;
    VkQueryPool out = VK_NULL_HANDLE;
    REQUIRE(vkCreateQueryPool(device, &info, nullptr, &out) == VK_SUCCESS);
    return out;
}

constexpr VkDeviceSize concurrent_bytes = 1u << 20;

// Before the groups. They submit on queue family 0: query resets and timestamp
// writes (graphics or compute) and, in "concurrent", transfers. Query values and
// device times are 64-bit, and the bracket and drift arithmetic takes one tick
// for one nanosecond. "concurrent" holds two buffers in two allocations.
void check_limits()
{
    VkQueueFamilyProperties families[8]{};
    uint32_t count = 8;
    instance_command<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        "vkGetPhysicalDeviceQueueFamilyProperties")(physical, &count, families);
    VkPhysicalDeviceProperties properties{};
    instance_command<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(
        physical, &properties);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = concurrent_bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer probe = VK_NULL_HANDLE;
    REQUIRE(vkCreateBuffer(device, &info, nullptr, &probe) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    vkGetBufferMemoryRequirements(device, probe, &needs);
    vkDestroyBuffer(device, probe, nullptr);
    const uint32_t type = select_type(needs);
    const VkDeviceSize heap = memory_properties.memoryHeaps[
        memory_properties.memoryTypes[type].heapIndex].size;
    std::printf("  queue family 0 flags=0x%x timestampValidBits=%u timestampPeriod=%g "
        "maxMemoryAllocationCount=%u memory type %u heap=%llu bytes, two buffers of "
        "%llu required bytes\n", families[0].queueFlags, families[0].timestampValidBits,
        properties.limits.timestampPeriod, properties.limits.maxMemoryAllocationCount,
        type, static_cast<unsigned long long>(heap),
        static_cast<unsigned long long>(needs.size));
    REQUIRE(count >= 1 && families[0].queueCount >= 1 &&
        (families[0].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)));
    REQUIRE(families[0].timestampValidBits == 64);
    REQUIRE(properties.limits.timestampPeriod == 1.0f);
    REQUIRE(properties.limits.maxMemoryAllocationCount >= 2);
    REQUIRE(needs.size <= heap / 2);
}

void test_same_clock()
{
    VkQueryPool queries = make_timestamps();
    uint64_t tightest = UINT64_MAX, widest = 0;
    for (int i = 0; i < 10; ++i) {
        const uint64_t before = query_timestamp(queries);
        const Sample sample = calibrate(get_calibrated);
        const uint64_t after = query_timestamp(queries);
        check_sample(sample);
        CHECK(before < sample.device_time && sample.device_time < after);
        if (sample.deviation < tightest) tightest = sample.deviation;
        if (sample.deviation > widest) widest = sample.deviation;
    }
    std::printf("  10 samples between query timestamps; deviation %llu..%llu ns\n",
        static_cast<unsigned long long>(tightest),
        static_cast<unsigned long long>(widest));
    vkDestroyQueryPool(device, queries, nullptr);
}

void test_single_domains()
{
    VkQueryPool queries = make_timestamps();
    for (int i = 0; i < 4; ++i) {
        uint64_t value = 0, deviation = 0;
        const int64_t before = host_ticks();
        REQUIRE(get_calibrated(device, 1, &both_domains[1], &value, &deviation) ==
            VK_SUCCESS);
        const int64_t after = host_ticks();
        CHECK(value >= static_cast<uint64_t>(before) &&
            value <= static_cast<uint64_t>(after));
        // Two counter reads and nothing else.
        CHECK(deviation >= 1 && deviation < 1000000);
        const uint64_t first = query_timestamp(queries);
        REQUIRE(get_calibrated(device, 1, &both_domains[0], &value, &deviation) ==
            VK_SUCCESS);
        const uint64_t last = query_timestamp(queries);
        CHECK(first < value && value < last);
        CHECK(deviation >= 1);
        // The order of the requested domains is the order of the results.
        const VkCalibratedTimestampInfoEXT reversed[2] = {both_domains[1],
            both_domains[0]};
        uint64_t values[2] = {0, 0};
        const int64_t start = host_ticks();
        REQUIRE(get_calibrated(device, 2, reversed, values, &deviation) == VK_SUCCESS);
        const int64_t end = host_ticks();
        CHECK(values[0] >= static_cast<uint64_t>(start) &&
            values[0] <= static_cast<uint64_t>(end));
        CHECK(values[1] > last && values[1] < query_timestamp(queries));
    }
    vkDestroyQueryPool(device, queries, nullptr);
}

#ifndef OSVGPU_TEST_FAKE_KMT
void test_correlation()
{
    std::vector<Sample> samples;
    for (int i = 0; i < 40; ++i) {
        samples.push_back(calibrate(get_calibrated));
        check_sample(samples.back());
        Sleep(i % 5 == 4 ? 400 : 20);
    }
    double worst_excess = -1e18, worst_error = 0, tightest = 1e18, widest = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        if (static_cast<double>(samples[i].deviation) < tightest)
            tightest = static_cast<double>(samples[i].deviation);
        if (static_cast<double>(samples[i].deviation) > widest)
            widest = static_cast<double>(samples[i].deviation);
        for (size_t j = 0; j < i; ++j) {
            CHECK(samples[i].device_time > samples[j].device_time);
            const double gpu = static_cast<double>(
                samples[i].device_time - samples[j].device_time);
            const double host = ticks_to_ns(static_cast<int64_t>(
                samples[i].counter - samples[j].counter));
            const double error = std::fabs(gpu - host);
            // What the two deviations allow, plus 0.1 percent between the
            // oscillators of the two clocks.
            const double allowed = static_cast<double>(samples[i].deviation) +
                static_cast<double>(samples[j].deviation) + 0.001 * host;
            if (error > worst_error) worst_error = error;
            if (error - allowed > worst_excess) worst_excess = error - allowed;
        }
    }
    CHECK(worst_excess <= 0);
    // A deviation far above a packet round trip would make calibration useless.
    CHECK(tightest < 20e6);
    std::printf("  40 samples over %.2f s: deviation %.0f..%.0f ns, largest "
        "disagreement %.0f ns, largest (disagreement - allowed) %.0f ns\n",
        ticks_to_ns(static_cast<int64_t>(samples.back().counter -
            samples.front().counter)) / 1e9, tightest, widest, worst_error,
        worst_excess);
}

// Calibration from one thread while another executes queue submissions.
void test_concurrent()
{
    constexpr VkDeviceSize size = concurrent_bytes;
    VkBuffer buffers[2]{};
    VkDeviceMemory memories[2]{};
    uint8_t *bytes[2]{};
    for (int i = 0; i < 2; ++i) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        REQUIRE(vkCreateBuffer(device, &info, nullptr, &buffers[i]) == VK_SUCCESS);
        VkMemoryRequirements needs{};
        vkGetBufferMemoryRequirements(device, buffers[i], &needs);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = select_type(needs);
        REQUIRE(vkAllocateMemory(device, &allocate, nullptr, &memories[i]) == VK_SUCCESS);
        REQUIRE(vkBindBufferMemory(device, buffers[i], memories[i], 0) == VK_SUCCESS);
        void *pointer = nullptr;
        REQUIRE(vkMapMemory(device, memories[i], 0, VK_WHOLE_SIZE, 0, &pointer) ==
            VK_SUCCESS);
        bytes[i] = static_cast<uint8_t *>(pointer);
    }
    VkQueryPool queries = make_timestamps();
    std::atomic<bool> done{false};
    std::atomic<unsigned> copies{0}, wrong_copies{0}, backwards{0};
    std::thread submitter([&] {
        uint64_t last = 0;
        for (unsigned round = 0; round < 12; ++round) {
            for (VkDeviceSize i = 0; i < size; ++i)
                bytes[0][i] = static_cast<uint8_t>(i * 7u + round);
            std::memset(bytes[1], 0, size);
            VkCommandBuffer commands = new_commands();
            const VkBufferCopy whole{0, 0, size};
            vkCmdCopyBuffer(commands, buffers[0], buffers[1], 1, &whole);
            vkCmdResetQueryPool(commands, queries, 0, 1);
            vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                queries, 0);
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
            submit(commands);
            if (std::memcmp(bytes[0], bytes[1], size)) ++wrong_copies;
            uint64_t value = 0;
            REQUIRE(vkGetQueryPoolResults(device, queries, 0, 1, sizeof(value), &value,
                8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS);
            if (value <= last) ++backwards;
            last = value;
            ++copies;
        }
        done = true;
    });
    uint64_t last = 0;
    unsigned calibrations = 0, during = 0;
    while (!done) {
        const unsigned at_start = copies;
        const Sample sample = calibrate(get_calibrated);
        check_sample(sample);
        CHECK(sample.device_time > last);
        last = sample.device_time;
        ++calibrations;
        if (!done && at_start < 12) ++during;
    }
    submitter.join();
    CHECK(copies == 12 && wrong_copies == 0 && backwards == 0);
    CHECK(during >= 5);
    std::printf("  %u calibrations (%u while submissions ran), %u submissions, "
        "wrong copies %u, timestamps going back %u\n", calibrations, during,
        copies.load(), wrong_copies.load(), backwards.load());
    vkDestroyQueryPool(device, queries, nullptr);
    for (int i = 0; i < 2; ++i) {
        vkDestroyBuffer(device, buffers[i], nullptr);
        vkFreeMemory(device, memories[i], nullptr);
    }
}
#endif

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = nullptr;
#ifdef OSVGPU_TEST_FAKE_KMT
    if (argc == 2 && !std::strncmp(argv[1], "--only=", 7)) only = argv[1] + 7;
    gipa = vk_icdGetInstanceProcAddr;
    osvgpu_fake_kmt::graphics_capable = true;
    osvgpu_fake_kmt::accept_other_packets = true;
    osvgpu_fake_kmt::extra_adapter_bits3 = OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP;
    std::puts("mode=offline-fixture (controlled GPU clock)");
#else
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv,
            {1, {"same-clock", "single-domains", "correlation", "concurrent"}}, args))
        return vulkan_probe::finish("arguments", 2);
    only = args.only;
    HMODULE loader = LoadLibraryA(args.positional[0]);
    if (!loader)
        return vulkan_probe::finish("vulkan setup", 2);
    if (probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    if (!gipa)
        return vulkan_probe::finish("vulkan setup", 2);
    std::puts("mode=native (installed driver)");
#endif
    group = "extensions";
    std::printf("group %s\n", group);
    test_extensions();
    std::printf("%s extensions VK_EXT_calibrated_timestamps VK_KHR_calibrated_timestamps\n",
        failures ? "FAIL" : "PASS");

    VkPhysicalDeviceProperties properties{};
    instance_command<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(
        physical, &properties);
    std::printf("device=%s vendor=%04x device_id=%04x\n", properties.deviceName,
        properties.vendorID, properties.deviceID);
    instance_command<PFN_vkGetPhysicalDeviceMemoryProperties>(
        "vkGetPhysicalDeviceMemoryProperties")(physical, &memory_properties);
    REQUIRE(open_device({VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME,
        VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME}, &device) == VK_SUCCESS);
#define LOAD(name) vk##name = reinterpret_cast<PFN_vk##name>( \
        reinterpret_cast<void *>(get_device_proc(device, "vk" #name))); REQUIRE(vk##name);
    DEVICE_COMMANDS(LOAD)
#undef LOAD
    auto calibrated_ext = reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(
        reinterpret_cast<void *>(get_device_proc(device, "vkGetCalibratedTimestampsEXT")));
    auto calibrated_khr = reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(
        reinterpret_cast<void *>(get_device_proc(device, "vkGetCalibratedTimestampsKHR")));
    REQUIRE(calibrated_ext && calibrated_khr);
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    REQUIRE(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);

    group = "limits";
    unsigned before = failures;
    check_limits();
    std::printf("%s limits queue, timestamps and memory\n",
        failures == before ? "PASS" : "FAIL");

    group = "time-domains";
    std::printf("group %s\n", group);
    before = failures;
    test_time_domains();
    std::printf("%s time-domains vkGetPhysicalDeviceCalibrateableTimeDomains{EXT,KHR}\n",
        failures == before ? "PASS" : "FAIL");

    struct Group { const char *name; void (*run)(); };
    const Group groups[] = {{"same-clock", test_same_clock},
        {"single-domains", test_single_domains},
#ifndef OSVGPU_TEST_FAKE_KMT
        {"correlation", test_correlation}, {"concurrent", test_concurrent},
#endif
    };
    // Every group runs once through each of the two entry points.
    // The driver may hand out one function for both names, so each pass is
    // labelled by the name it was looked up with.
    const struct { PFN_vkGetCalibratedTimestampsEXT call; const char *name; } entries[] = {
        {calibrated_ext, "vkGetCalibratedTimestampsEXT"},
        {calibrated_khr, "vkGetCalibratedTimestampsKHR"}};
    for (const auto &entry : entries) {
        get_calibrated = entry.call;
        const char *command = entry.name;
        for (const Group &item : groups) {
            if (only && std::strcmp(only, item.name)) continue;
            group = item.name;
            std::printf("group %s\n", group);
            before = failures;
            item.run();
            std::printf("%s %s %s\n", failures == before ? "PASS" : "FAIL", item.name,
                command);
        }
    }
#ifdef OSVGPU_TEST_FAKE_KMT
    // Offline only: a device sample whose report never arrived.
    group = "lost-report";
    {
        before = failures;
        osvgpu_fake_kmt::lose_timestamp_report = true;
        uint64_t values[2] = {7, 7}, deviation = 7;
        CHECK(calibrated_ext(device, 2, both_domains, values, &deviation) ==
            VK_ERROR_DEVICE_LOST);
        CHECK(values[0] == 7 && values[1] == 7 && deviation == 7);
        CHECK(calibrated_ext(device, 2, both_domains, values, &deviation) ==
            VK_ERROR_DEVICE_LOST);
        std::printf("%s lost-report (offline control)\n",
            failures == before ? "PASS" : "FAIL");
    }
    CHECK(osvgpu_fake_kmt::rejected_renders == 0);
#endif
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr);
    instance_command<PFN_vkDestroyInstance>("vkDestroyInstance")(instance, nullptr);
    std::printf("RESULT %s: checks=%u failures=%u\n", failures ? "fail" : "pass",
        checks.load(), failures.load());
#ifndef OSVGPU_TEST_FAKE_KMT
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
#else
    return failures ? 1 : 0;
#endif
}
