// SPDX-License-Identifier: MIT
// The ICD against the two forms of the adapter record, through the public
// Vulkan entry points. Offline only: test_vulkan_adapter_record_fixture.exe is
// the ICD with tests/vulkan_image_fake_kmt.hpp.
//
// A miniport built before features3 answers the ICD's 28-byte query with 24
// bytes and size 24; the current one with 28 and size 28. With either, the
// adapter is enumerated and usable. The discovery probe here is the first step
// of the production probe, osvgpu_open_wddm_transfer_queue, so enumeration
// passes through its record check. The queue families come from the shader
// queue probe, and the copy_commands2 listing from the transfer2 probe.
//
// The stand-in miniport also reports the third-word timestamp bit. With the
// 24-byte form that word is not written, and the stale bytes in its place have
// the bit set: no timestamps or calibrated timestamps may be offered then.
#define VK_NO_PROTOTYPES
#include "vulkan_image_fake_kmt.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <cstdio>
#include <cstring>
#include <vector>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);

namespace {

unsigned checks, failures;
UINT record_bytes;

#define CHECK(expression) do { ++checks; if (!(expression)) { ++failures; \
    std::printf("FAIL record=%u line %d: %s\n", record_bytes, __LINE__, #expression); } } while (0)

NTSTATUS record_probe(void *, LUID luid)
{
    osvgpu_wddm_probe_state state{};
    D3DKMT_CREATECONTEXT context{};
    const NTSTATUS status = osvgpu_open_wddm_transfer_queue(luid, state, context,
        fixture_wddm_calls);
    const NTSTATUS cleanup = osvgpu_cleanup_wddm_probe(state, fixture_wddm_calls);
    return status != STATUS_SUCCESS ? status : cleanup;
}

template <typename F> F command(VkInstance instance, const char *name)
{
    return reinterpret_cast<F>(reinterpret_cast<void *>(
        vk_icdGetInstanceProcAddr(instance, name)));
}

// What an application sees of one miniport.
void run(UINT bytes, bool usable)
{
    record_bytes = bytes;
    osvgpu_fake_kmt::miniport_record_bytes = bytes;
    const unsigned failures_before = failures;

    const char *properties2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.enabledExtensionCount = 1;
    create.ppEnabledExtensionNames = &properties2;
    VkInstance instance = VK_NULL_HANDLE;
    CHECK(command<PFN_vkCreateInstance>(VK_NULL_HANDLE, "vkCreateInstance")(
        &create, nullptr, &instance) == VK_SUCCESS);
    if (!instance) return;
    static const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
        record_probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);

    auto enumerate = command<PFN_vkEnumeratePhysicalDevices>(instance,
        "vkEnumeratePhysicalDevices");
    uint32_t count = 99;
    CHECK(enumerate(instance, &count, nullptr) == VK_SUCCESS);
    CHECK(count == (usable ? 1u : 0u));
    const uint32_t enumerated = count;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkQueueFlags flags = 0;
    bool copy_commands2 = false;
    uint32_t timestamp_bits = 0;
    bool calibrated = false;
    VkResult device_result = VK_ERROR_UNKNOWN;
    if (usable && count == 1) {
        CHECK(enumerate(instance, &count, &physical) == VK_SUCCESS && count == 1);
        uint32_t families = 1;
        VkQueueFamilyProperties family{};
        command<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(instance,
            "vkGetPhysicalDeviceQueueFamilyProperties")(physical, &families, &family);
        flags = family.queueFlags;
        CHECK((flags & VK_QUEUE_TRANSFER_BIT) && (flags & VK_QUEUE_GRAPHICS_BIT));
        timestamp_bits = family.timestampValidBits;
        const bool third_word = bytes == sizeof(osvgpu_umd_adapter_info);
        CHECK(timestamp_bits == (third_word ? 64u : 0u));
        VkPhysicalDeviceProperties properties{};
        command<PFN_vkGetPhysicalDeviceProperties>(instance,
            "vkGetPhysicalDeviceProperties")(physical, &properties);
        CHECK(properties.limits.timestampPeriod == (third_word ? 1.0f : 0.0f));
        CHECK(properties.limits.timestampComputeAndGraphics ==
            (third_word ? VK_TRUE : VK_FALSE));

        auto extensions = command<PFN_vkEnumerateDeviceExtensionProperties>(instance,
            "vkEnumerateDeviceExtensionProperties");
        uint32_t extension_count = 0;
        CHECK(extensions(physical, nullptr, &extension_count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> list(extension_count);
        CHECK(extensions(physical, nullptr, &extension_count, list.data()) == VK_SUCCESS);
        for (const auto &item : list) {
            if (!std::strcmp(item.extensionName, VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME))
                copy_commands2 = true;
            if (!std::strcmp(item.extensionName, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME))
                calibrated = true;
        }
        CHECK(copy_commands2);
        CHECK(calibrated == third_word);

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;
        VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue;
        VkDevice device = VK_NULL_HANDLE;
        device_result = command<PFN_vkCreateDevice>(instance, "vkCreateDevice")(
            physical, &device_info, nullptr, &device);
        CHECK(device_result == VK_SUCCESS);
        if (device)
            reinterpret_cast<PFN_vkDestroyDevice>(reinterpret_cast<void *>(
                command<PFN_vkGetDeviceProcAddr>(instance, "vkGetDeviceProcAddr")(
                    device, "vkDestroyDevice")))(device, nullptr);
    }
    command<PFN_vkDestroyInstance>(instance, "vkDestroyInstance")(instance, nullptr);
    std::printf("%s miniport record=%u: enumerated=%u queue-flags=0x%x copy_commands2=%d "
        "timestampValidBits=%u calibrated_timestamps=%d create-device=%d\n",
        failures == failures_before ? "PASS" : "FAIL", bytes, enumerated, flags,
        copy_commands2, timestamp_bits, calibrated, usable ? device_result : 0);
}

bool isolated_bit, binding_accepted;

NTSTATUS APIENTRY query_isolated(const D3DKMT_QUERYADAPTERINFO *args)
{
    const NTSTATUS status = osvgpu_fake_kmt::query_adapter(args);
    if (status != STATUS_SUCCESS) return status;
    auto *reply = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    reply->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
    if (reply->size == sizeof(*reply) && isolated_bit)
        reply->features3 |= OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY bind_isolated(const D3DKMT_ESCAPE *args)
{
    CHECK(args && args->hDevice && args->PrivateDriverDataSize == sizeof(osvgpu_escape_packet));
    const auto *packet = static_cast<const osvgpu_escape_packet *>(args->pPrivateDriverData);
    CHECK(packet->operation == OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS);
    return binding_accepted ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY create_isolated_context(D3DKMT_CREATECONTEXT *args)
{
    static D3DDDI_ALLOCATIONLIST references[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS + 1];
    const NTSTATUS status = osvgpu_fake_kmt::create_context(args);
    if (status == STATUS_SUCCESS) {
        args->pAllocationList = references;
        args->AllocationListSize = ARRAYSIZE(references);
    }
    return status;
}

void check_isolated()
{
    auto calls = fixture_wddm_calls;
    calls.create_context = create_isolated_context;
    calls.query_adapter = query_isolated;
    calls.escape = bind_isolated;
    const LUID luid{1, 0};
    for (const UINT bytes : {UINT{sizeof(osvgpu_umd_adapter_info)}, UINT{OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES}}) {
        osvgpu_fake_kmt::miniport_record_bytes = bytes;
        record_bytes = bytes;
        for (const bool bit : {false, true}) {
            isolated_bit = bit;
            for (const bool accepted : {false, true}) {
                binding_accepted = accepted;
                osvgpu_wddm_probe_state state{};
                D3DKMT_CREATECONTEXT context{};
                CHECK(osvgpu_open_wddm_transfer_queue(luid, state, context, calls) == STATUS_SUCCESS);
                CHECK(state.isolated_general_compute == (bit && accepted && bytes == sizeof(osvgpu_umd_adapter_info)));
                CHECK(osvgpu_cleanup_wddm_probe(state, calls) == STATUS_SUCCESS);
            }
        }
    }
}

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    (void)osvgpu_fake_kmt::probe; // record_probe replaces the stand-in's probe
    osvgpu_fake_kmt::graphics_capable = true;
    osvgpu_fake_kmt::accept_other_packets = true;
    osvgpu_fake_kmt::extra_adapter_bits = OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED;
    osvgpu_fake_kmt::extra_adapter_bits3 = OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP;
    run(sizeof(osvgpu_umd_adapter_info), true);
    run(OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES, true);
    for (const UINT unknown : {20u, 26u, 32u}) run(unknown, false);
    run(sizeof(osvgpu_umd_adapter_info), true);
    check_isolated();
    std::printf("RESULT %s: checks=%u failures=%u\n", failures ? "fail" : "pass",
        checks, failures);
    return failures ? 1 : 0;
}
