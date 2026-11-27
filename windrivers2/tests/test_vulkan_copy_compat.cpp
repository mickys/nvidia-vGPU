// SPDX-License-Identifier: MIT
// This ICD on a miniport that predates OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128
// (2026.11.27.357). Copies for which that miniport builds the qualified
// surfaces must work. Every other copy must fail with a lost device before it
// reaches the miniport. Offline only: tests/vulkan_fake_miniport.c models both
// miniports. The opposite pairing (an older ICD on this miniport) is covered by
// tests/test_wddm_c6_callbacks.c.
#include "vulkan_fake_kmt.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);

#define REQUIRE(expression) do { if (!(expression)) { \
    std::printf("FAIL line %d: %s\nRESULT fail\n", __LINE__, #expression); \
    std::fflush(stdout); std::exit(1); } } while (0)

static VkInstance instance;
static VkPhysicalDevice physical;
#define INSTANCE_FN(name) auto name = reinterpret_cast<PFN_##name>( \
    vk_icdGetInstanceProcAddr(instance, #name))

static constexpr VkDeviceSize buffer_bytes = 32 * 4096;

enum class kind { copy, fill, update };
struct operation {
    kind type;
    VkDeviceSize source, destination, size;
};

struct outcome {
    VkResult result;
    unsigned long renders; // packets that reached the miniport for this submit
    bool bytes_match, destination_untouched;
};

// One fresh device per operation: a refused copy leaves the device lost.
static outcome submit(const operation &op)
{
    INSTANCE_FN(vkCreateDevice); INSTANCE_FN(vkGetDeviceProcAddr);
#define DEVICE_FN(name) auto name = reinterpret_cast<PFN_##name>( \
    vkGetDeviceProcAddr(device, #name)); REQUIRE(name)
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    const char *extension = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = &extension;
    VkDevice device = VK_NULL_HANDLE;
    REQUIRE(vkCreateDevice(physical, &device_info, nullptr, &device) == VK_SUCCESS);
    DEVICE_FN(vkDestroyDevice); DEVICE_FN(vkGetDeviceQueue); DEVICE_FN(vkCreateBuffer);
    DEVICE_FN(vkDestroyBuffer); DEVICE_FN(vkAllocateMemory); DEVICE_FN(vkFreeMemory);
    DEVICE_FN(vkBindBufferMemory); DEVICE_FN(vkMapMemory); DEVICE_FN(vkCreateCommandPool);
    DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkAllocateCommandBuffers);
    DEVICE_FN(vkBeginCommandBuffer); DEVICE_FN(vkEndCommandBuffer);
    DEVICE_FN(vkCmdCopyBuffer); DEVICE_FN(vkCmdFillBuffer); DEVICE_FN(vkCmdUpdateBuffer);
    DEVICE_FN(vkCmdPipelineBarrier); DEVICE_FN(vkQueueSubmit); DEVICE_FN(vkQueueWaitIdle);
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, 0, 0, &queue);

    VkBuffer buffers[2]{};
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = buffer_bytes;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkMemoryAllocateInfo memory_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    memory_info.allocationSize = 2 * buffer_bytes;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    REQUIRE(vkAllocateMemory(device, &memory_info, nullptr, &memory) == VK_SUCCESS);
    for (unsigned i = 0; i < 2; ++i) {
        REQUIRE(vkCreateBuffer(device, &buffer_info, nullptr, &buffers[i]) == VK_SUCCESS);
        REQUIRE(vkBindBufferMemory(device, buffers[i], memory, i * buffer_bytes) == VK_SUCCESS);
    }
    void *pointer = nullptr;
    REQUIRE(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &pointer) == VK_SUCCESS);
    auto *mapped = static_cast<unsigned char *>(pointer);
    std::vector<unsigned char> expected(2 * buffer_bytes);
    for (size_t i = 0; i < expected.size(); ++i)
        expected[i] = mapped[i] = static_cast<unsigned char>(i ^ (i >> 7) ^ (i >> 13));
    const std::vector<unsigned char> before = expected;

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool = VK_NULL_HANDLE;
    REQUIRE(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command_info.commandPool = pool;
    command_info.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    REQUIRE(vkAllocateCommandBuffers(device, &command_info, &command) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    REQUIRE(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
    unsigned char *model = expected.data() + buffer_bytes;
    if (op.type == kind::copy) {
        const VkBufferCopy region{op.source, op.destination, op.size};
        vkCmdCopyBuffer(command, buffers[0], buffers[1], 1, &region);
        std::memcpy(model + op.destination, expected.data() + op.source,
            static_cast<size_t>(op.size));
    } else if (op.type == kind::fill) {
        vkCmdFillBuffer(command, buffers[1], op.destination, op.size, 0xa1b2c3d4u);
        const uint32_t word = 0xa1b2c3d4u;
        for (VkDeviceSize i = 0; i < op.size; i += 4)
            std::memcpy(model + op.destination + i, &word, 4);
    } else {
        std::vector<unsigned char> data(static_cast<size_t>(op.size), 0x3c);
        vkCmdUpdateBuffer(command, buffers[1], op.destination, op.size, data.data());
        std::memcpy(model + op.destination, data.data(), data.size());
    }
    VkMemoryBarrier to_host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    to_host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &to_host, 0, nullptr, 0, nullptr);
    REQUIRE(vkEndCommandBuffer(command) == VK_SUCCESS);
    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command;
    outcome out{};
    const unsigned long renders = osvgpu_fake_kmt::renders;
    out.result = vkQueueSubmit(queue, 1, &submit_info, VK_NULL_HANDLE);
    if (out.result == VK_SUCCESS) out.result = vkQueueWaitIdle(queue);
    out.renders = osvgpu_fake_kmt::renders - renders;
    out.bytes_match = !std::memcmp(mapped, expected.data(), expected.size());
    out.destination_untouched = !std::memcmp(mapped, before.data(), before.size());

    vkDestroyCommandPool(device, pool, nullptr);
    for (VkBuffer buffer : buffers) vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    vkDestroyDevice(device, nullptr);
    return out;
#undef DEVICE_FN
}

// The ICD's gate admits a packet exactly when the released miniport would
// describe it with the same surfaces as this tree's miniport.
static unsigned long check_gate_equivalence()
{
    std::vector<UINT> lengths;
    for (UINT n = 1; n <= 260; ++n) lengths.push_back(n);
    for (UINT n : {4095u, 4096u, 4097u, 16320u, 16384u, 32768u, 65216u, 65279u, 65280u,
             65281u, 65344u, 65408u, 65472u})
        lengths.push_back(n);
    unsigned long checked = 0, admitted = 0;
    for (UINT source = 0; source < 192; ++source)
        for (UINT destination = 0; destination < 192; ++destination)
            for (const UINT n : lengths) {
                const UINT s = 131072 + source, d = 262144 + destination;
                const bool gate = osvgpu_copy_safe_without_pitch128(s, d, n);
                REQUIRE(gate == (osvgpu_fake_same_geometry(s, d, n) != 0));
                admitted += gate;
                ++checked;
            }
    for (UINT n = 1; n <= 65472; ++n)
        for (const UINT offset : {0u, 1u, 63u, 64u, 127u}) {
            const bool gate = osvgpu_copy_safe_without_pitch128(offset, offset, n);
            REQUIRE(gate == (osvgpu_fake_same_geometry(offset, offset, n) != 0));
            admitted += gate;
            ++checked;
        }
    std::printf("PASS gate equals identical 357 and 128-grid surfaces: %lu packets, "
        "%lu admitted\n", checked, admitted);
    return admitted;
}

int main()
{
    REQUIRE(check_gate_equivalence() > 0);
    auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        vk_icdGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    REQUIRE(vkCreateInstance && vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS);
    const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
        osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
    INSTANCE_FN(vkEnumeratePhysicalDevices);
    uint32_t count = 1;
    REQUIRE(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS && count == 1);

    const operation safe[] = {
        {kind::copy, 0, 0, 4096}, {kind::copy, 0, 0, 128}, {kind::copy, 32, 32, 192},
        {kind::copy, 1, 3, 200}, {kind::copy, 0, 0, 32768}, {kind::copy, 0, 0, 65280},
        {kind::copy, 0, 0, 65536}, {kind::copy, 0, 0, buffer_bytes},
        {kind::fill, 0, 0, buffer_bytes}, {kind::update, 0, 0, 4096}};
    // One packet each: nothing may reach the miniport. The first eight are
    // shapes that fault, are unproven, or were reported to hang on 357.
    const operation refused[] = {
        {kind::copy, 0, 0, 64}, {kind::copy, 1, 3, 1}, {kind::copy, 0, 0, 16320},
        {kind::copy, 4096, 4096, 192}, {kind::copy, 64, 64, 128},
        {kind::copy, 0, 64, 128}, {kind::fill, 0, 0, 4}, {kind::update, 0, 4092, 4}};

    osvgpu_fake_kmt::released_miniport = true;
    for (const operation &op : safe) {
        const outcome out = submit(op);
        std::printf("357 miniport, admitted: type=%d src=%llu dst=%llu bytes=%llu result=%d "
            "packets=%lu\n", static_cast<int>(op.type),
            static_cast<unsigned long long>(op.source),
            static_cast<unsigned long long>(op.destination),
            static_cast<unsigned long long>(op.size), out.result, out.renders);
        REQUIRE(out.result == VK_SUCCESS && out.renders && out.bytes_match);
    }
    for (const operation &op : refused) {
        const outcome out = submit(op);
        std::printf("357 miniport, refused: type=%d src=%llu dst=%llu bytes=%llu result=%d "
            "packets=%lu\n", static_cast<int>(op.type),
            static_cast<unsigned long long>(op.source),
            static_cast<unsigned long long>(op.destination),
            static_cast<unsigned long long>(op.size), out.result, out.renders);
        REQUIRE(out.result == VK_ERROR_DEVICE_LOST && !out.renders && out.destination_untouched);
    }
    // A split copy whose tail is not admitted: the admitted first packet runs,
    // the 192-byte tail never reaches the miniport.
    const outcome split = submit({kind::copy, 0, 0, 65472});
    REQUIRE(split.result == VK_ERROR_DEVICE_LOST && split.renders == 1);
    REQUIRE(!osvgpu_fake_kmt::faults && !osvgpu_fake_kmt::rejected_renders);
    REQUIRE(osvgpu_fake_kmt::largest_packet <= OSVGPU_VULKAN_COPY_CHUNK_BYTES);
    std::puts("PASS this ICD on the 357 model: admitted copies are byte-exact, every other "
        "copy is a lost device, 0 packets faulted the adapter");

    // Control: the model does fault on what an ICD without the gate sends.
    {
        std::vector<unsigned char> a(8192, 1), b(8192, 2);
        const osvgpu_fake_buffer from{a.data(), 0x100000000ull, a.size()};
        const osvgpu_fake_buffer to{b.data(), 0x101000000ull, b.size()};
        uint32_t rectangles = 0;
        REQUIRE(osvgpu_fake_copy(1, &from, &to, 0, 0, 64, &rectangles) ==
            OSVGPU_FAKE_COPY_FAULT && b[0] == 2);
        REQUIRE(osvgpu_fake_copy(0, &from, &to, 0, 0, 64, &rectangles) ==
            OSVGPU_FAKE_COPY_DONE && rectangles == 1 && b[63] == 1 && b[64] == 2);
    }

    // The same operations all succeed on this tree's miniport.
    osvgpu_fake_kmt::released_miniport = false;
    for (const operation &op : refused) {
        const outcome out = submit(op);
        REQUIRE(out.result == VK_SUCCESS && out.renders == 1 && out.bytes_match);
    }
    const outcome whole = submit({kind::copy, 0, 0, 65472});
    REQUIRE(whole.result == VK_SUCCESS && whole.renders == 2 && whole.bytes_match);
    REQUIRE(!osvgpu_fake_kmt::faults && !osvgpu_fake_kmt::rejected_renders &&
        !osvgpu_fake_kmt::live_allocations);
    std::puts("PASS this ICD on this miniport: the refused set is byte-exact");

    INSTANCE_FN(vkDestroyInstance);
    vkDestroyInstance(instance, nullptr);
    std::puts("RESULT pass");
    return 0;
}
