#include "vulkan_transfer_qualification_logic.hpp"
// SPDX-License-Identifier: MIT
#define WIN32_NO_STATUS
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>

#include "../src/um/osvgpu_vulkan_wddm.hpp"

#define VK_NO_PROTOTYPES
#include <vulkan/vk_icd.h>

#include <cassert>
#include <atomic>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <limits>
#include <malloc.h>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

extern "C" PFN_vkGetDeviceQueue2 osvgpu_vulkan_fixture_device_queue2();
extern "C" void osvgpu_vulkan_fixture_fail_layout_allocation_after(int);
extern "C" void WINAPI osvgpu_vulkan_test_get_properties2(
    VkPhysicalDevice, VkPhysicalDeviceProperties2 *);
extern "C" void WINAPI osvgpu_vulkan_test_get_format_properties2(
    VkPhysicalDevice, VkFormat, VkFormatProperties2 *);
extern "C" VkResult WINAPI osvgpu_vulkan_test_get_image_format_properties2(
    VkPhysicalDevice, const VkPhysicalDeviceImageFormatInfo2 *, VkImageFormatProperties2 *);
extern "C" bool osvgpu_vulkan_fixture_descriptor_buffer_layout(
    VkDescriptorSetLayout, const VkDeviceSize *, VkDeviceSize *, uint32_t, VkDeviceSize *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL
osvgpu_vulkan_fixture_transition_image_layout(VkDevice, uint32_t,
    const VkHostImageLayoutTransitionInfo *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image(
    VkDevice, VkImage, VkImageLayout, uint32_t, const VkMemoryToImageCopy *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image_ext(
    VkDevice, VkImage, VkImageLayout, uint32_t, const VkMemoryToImageCopyEXT *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory(
    VkDevice, VkImage, VkImageLayout, uint32_t, const VkImageToMemoryCopy *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory_ext(
    VkDevice, VkImage, VkImageLayout, uint32_t, const VkImageToMemoryCopyEXT *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image_info(
    VkDevice, const VkCopyMemoryToImageInfo *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image_info_ext(
    VkDevice, const VkCopyMemoryToImageInfoEXT *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory_info(
    VkDevice, const VkCopyImageToMemoryInfo *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory_info_ext(
    VkDevice, const VkCopyImageToMemoryInfoEXT *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_image(
    VkDevice, const VkCopyImageToImageInfo *);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_image_ext(
    VkDevice, const VkCopyImageToImageInfoEXT *);
extern "C" void VKAPI_CALL osvgpu_vulkan_fixture_set_queue_busy_for_test(VkDevice, VkBool32);
extern "C" void osvgpu_vulkan_fixture_fail_descriptor_allocation_after(int);
extern "C" VkDeviceAddress osvgpu_vulkan_fixture_register_descriptor_buffer_address(
    VkDevice, VkBuffer);
extern "C" void osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(
    VkCommandBuffer, uint32_t, const VkDescriptorBufferBindingInfoEXT *);
extern "C" void osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(
    VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t,
    const uint32_t *, const VkDeviceSize *);
extern "C" bool osvgpu_vulkan_fixture_descriptor_buffer_recording_state(
    VkCommandBuffer, uint32_t, uint32_t, bool, VkPipelineLayout,
    VkPipelineBindPoint, uint32_t, uint32_t, const uint32_t *, const VkDeviceSize *);
extern "C" size_t osvgpu_vulkan_fixture_sampler_descriptor_size(void);
extern "C" bool osvgpu_vulkan_fixture_encode_sampler_descriptor(
    VkDevice, VkSampler, void *, size_t);
extern "C" bool osvgpu_vulkan_fixture_encode_descriptor(
    VkDevice, VkDescriptorType, VkSampler, void *, size_t);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_clear_color_image(
    VkCommandBuffer, VkImage, VkImageLayout, const VkClearColorValue *, uint32_t, const VkImageSubresourceRange *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_get_image_subresource_layout2(
    VkDevice, VkImage, const VkImageSubresource2 *, VkSubresourceLayout2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_get_device_image_subresource_layout(
    VkDevice, const VkDeviceImageSubresourceInfo *, VkSubresourceLayout2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_get_device_image_subresource_layout_khr(
    VkDevice, const VkDeviceImageSubresourceInfoKHR *, VkSubresourceLayout2KHR *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_image2(
    VkCommandBuffer, const VkCopyImageInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_image2_khr(
    VkCommandBuffer, const VkCopyImageInfo2KHR *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_blit_image(
    VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, uint32_t,
    const VkImageBlit *, VkFilter);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_blit_image2(
    VkCommandBuffer, const VkBlitImageInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_blit_image2_khr(
    VkCommandBuffer, const VkBlitImageInfo2KHR *);
extern "C" void osvgpu_vulkan_fixture_fail_semaphore_allocation_after(int);
extern "C" void osvgpu_vulkan_fixture_fail_command_allocation_after(int);
extern "C" void osvgpu_vulkan_fixture_fail_command_record_allocation_after(int);
extern "C" void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2(
    VkCommandBuffer, const VkDependencyInfo *);
extern "C" void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(
    VkCommandBuffer, const VkDependencyInfoKHR *);
extern "C" uint32_t osvgpu_vulkan_fixture_barrier2_record_count(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_barrier2_scope_matches(VkCommandBuffer,
    uint32_t, VkPipelineStageFlags2, VkPipelineStageFlags2, VkAccessFlags2, VkAccessFlags2,
    VkStructureType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
extern "C" void osvgpu_vulkan_fixture_fail_submit_allocation_after(int);
extern "C" void osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(int);
extern "C" void osvgpu_vulkan_fixture_timeline_observer(
    void (*)(const uint64_t *, uint32_t, const uint64_t *, uint32_t));
extern "C" int osvgpu_vulkan_fixture_timeline_live_arrays();
struct qpc_fixture_sample { uint64_t value, frequency; };
extern "C" void osvgpu_vulkan_fixture_qpc_samples(const qpc_fixture_sample *, uint32_t);
extern "C" VkResult osvgpu_vulkan_fixture_calibrate_qpc(uint64_t *, uint64_t *);
extern "C" void WINAPI osvgpu_vulkan_fixture_set_buffer_gpu_address(VkBuffer, uint64_t);
extern "C" VkDeviceAddress WINAPI osvgpu_vulkan_fixture_buffer_gpu_address(VkDevice, VkBuffer);
static uint64_t *observed_wait_source;
static uint64_t *observed_signal_source;
static int observed_snapshots;
static void observe_timeline_snapshot(const uint64_t *wait, uint32_t wc,
    const uint64_t *signal, uint32_t sc)
{
    assert(wc == 2 && sc == 2 && wait && signal);
    assert(wait[0] == 0 && wait[1] == 41 && signal[0] == 0 && signal[1] == 73);
    observed_wait_source[1] = 111;
    observed_signal_source[1] = 222;
    assert(wait[1] == 41 && signal[1] == 73);
    ++observed_snapshots;
}

extern "C" uint32_t osvgpu_vulkan_fixture_pending_occurrences(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_fence_in_flight(VkFence);
extern "C" bool osvgpu_vulkan_fixture_resource_live(VkDevice, VkBuffer, VkImage, VkEvent);
extern "C" void osvgpu_vulkan_fixture_timeline_cleanup_observer(HANDLE, HANDLE);
static VkCommandBuffer observed_primary, observed_repeated;
static VkCommandBuffer *submit_input_to_clear;
static VkFence observed_fence;
static unsigned observed_pending_calls, observed_repeated_count;
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_create_buffer_view(
    VkDevice, const VkBufferViewCreateInfo *, const VkAllocationCallbacks *, VkBufferView *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_destroy_buffer_view(
    VkDevice, VkBufferView, const VkAllocationCallbacks *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_set_event(
    VkCommandBuffer, VkEvent, VkPipelineStageFlags);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_reset_event(
    VkCommandBuffer, VkEvent, VkPipelineStageFlags);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_wait_events(
    VkCommandBuffer, uint32_t, const VkEvent *, VkPipelineStageFlags, VkPipelineStageFlags,
    uint32_t, const VkMemoryBarrier *, uint32_t, const VkBufferMemoryBarrier *,
    uint32_t, const VkImageMemoryBarrier *);
extern "C" void osvgpu_vulkan_fixture_observe_fence_wait(HANDLE);
extern "C" void osvgpu_vulkan_fixture_observe_event_wait(VkDevice, HANDLE);
struct fence_wait_args {
    PFN_vkWaitForFences wait;
    VkDevice device;
    VkFence fence;
    VkResult result;
};
static DWORD WINAPI fence_wait_thread(void *opaque)
{
    auto *args = static_cast<fence_wait_args *>(opaque);
    args->result = args->wait(args->device, 1, &args->fence, VK_TRUE, UINT64_C(5000000000));
    return 0;
}
static HANDLE start_fence_wait(fence_wait_args *args, HANDLE entered)
{
    osvgpu_vulkan_fixture_observe_fence_wait(entered);
    HANDLE thread = CreateThread(nullptr, 0, fence_wait_thread, args, 0, nullptr);
    assert(thread && WaitForSingleObject(entered, 3000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(thread, 0) == WAIT_TIMEOUT);
    return thread;
}
static void finish_fence_wait(HANDLE thread, HANDLE entered, fence_wait_args *args, VkResult expected)
{
    assert(WaitForSingleObject(thread, 3000) == WAIT_OBJECT_0 && args->result == expected);
    osvgpu_vulkan_fixture_observe_fence_wait(nullptr);
    CloseHandle(thread);
    CloseHandle(entered);
}
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_buffer2(
    VkCommandBuffer, const VkCopyBufferInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_buffer2_khr(
    VkCommandBuffer, const VkCopyBufferInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(
    VkCommandBuffer, const VkCopyBufferToImageInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(
    VkCommandBuffer, const VkCopyBufferToImageInfo2KHR *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(
    VkCommandBuffer, const VkCopyImageToBufferInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(
    VkCommandBuffer, const VkCopyImageToBufferInfo2KHR *);

extern "C" NTSTATUS osvgpu_vulkan_fixture_attach_buffers(VkDevice, void *, void *,
    VkBuffer *, VkBuffer *);
extern "C" VkResult osvgpu_vulkan_fixture_append_pipeline_cache_payload(
    VkDevice, VkPipelineCache, const void *, size_t);
extern "C" VkResult WINAPI osvgpu_vulkan_fixture_create_debug_utils_messenger(
    VkInstance, const VkDebugUtilsMessengerCreateInfoEXT *, const VkAllocationCallbacks *,
    VkDebugUtilsMessengerEXT *);
extern "C" void WINAPI osvgpu_vulkan_fixture_destroy_debug_utils_messenger(
    VkInstance, VkDebugUtilsMessengerEXT, const VkAllocationCallbacks *);
extern "C" void WINAPI osvgpu_vulkan_fixture_submit_debug_utils_message(
    VkInstance, VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(
    VkInstance, const char *);
static VkResult create_debug_utils_instance(const VkInstanceCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkInstance *out)
{
    return reinterpret_cast<PFN_vkCreateInstance>(vk_icdGetInstanceProcAddr(
        VK_NULL_HANDLE, "vkCreateInstance"))(info, allocator, out);
}
extern "C" bool osvgpu_vulkan_fixture_pipeline_layout_state(VkDevice,
    VkPipelineLayout, uint32_t, const VkDescriptorSetLayoutBinding *, uint32_t,
    const VkPushConstantRange *);
extern "C" VkResult osvgpu_vulkan_fixture_create_descriptor_update_template(
    VkDevice, const VkDescriptorUpdateTemplateCreateInfo *, const VkAllocationCallbacks *,
    VkDescriptorUpdateTemplate *);
extern "C" void osvgpu_vulkan_fixture_destroy_descriptor_update_template(
    VkDevice, VkDescriptorUpdateTemplate, const VkAllocationCallbacks *);
extern "C" bool osvgpu_vulkan_fixture_descriptor_update_template_state(
    VkDevice, VkDescriptorUpdateTemplate, const VkDescriptorUpdateTemplateEntry *, uint32_t);
extern "C" bool osvgpu_vulkan_fixture_descriptor_binding_state(VkCommandBuffer,
    uint32_t, VkPipelineLayout, VkPipelineBindPoint, uint32_t, uint32_t,
    const VkDescriptorSet *, uint32_t, const uint32_t *, VkPipelineBindPoint = VK_PIPELINE_BIND_POINT_MAX_ENUM);
extern "C" void WINAPI osvgpu_vulkan_test_bind_descriptor_sets2_khr(
    VkCommandBuffer, const VkBindDescriptorSetsInfo *);
extern "C" void WINAPI osvgpu_vulkan_test_bind_descriptor_sets2_core(
    VkCommandBuffer, const VkBindDescriptorSetsInfo *);
extern "C" void osvgpu_vulkan_fixture_fail_command_allocation_after(int);
extern "C" bool osvgpu_vulkan_fixture_push_descriptor_state(VkCommandBuffer,
    uint32_t, VkPipelineLayout, VkPipelineBindPoint, uint32_t,
    const VkWriteDescriptorSet *, uint32_t);
extern "C" void osvgpu_vulkan_fixture_fail_push_allocation_after(int);
extern "C" bool osvgpu_vulkan_fixture_push_descriptor_stage_state(
    VkCommandBuffer, uint32_t, VkShaderStageFlags);
extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_set2_khr(
    VkCommandBuffer, const VkPushDescriptorSetInfo *);
extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_set2_core(
    VkCommandBuffer, const VkPushDescriptorSetInfo *);
extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_template2_khr(
    VkCommandBuffer, const VkPushDescriptorSetWithTemplateInfo *);
extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_template2_core(
    VkCommandBuffer, const VkPushDescriptorSetWithTemplateInfo *);
extern "C" void osvgpu_vulkan_fixture_cmd_set_event(VkCommandBuffer, VkEvent,
    VkPipelineStageFlags);
extern "C" VkResult WINAPI osvgpu_vulkan_fixture_set_debug_utils_object_name(
    VkDevice, const VkDebugUtilsObjectNameInfoEXT *);
extern "C" VkResult WINAPI osvgpu_vulkan_fixture_set_debug_utils_object_tag(
    VkDevice, const VkDebugUtilsObjectTagInfoEXT *);
extern "C" bool WINAPI osvgpu_vulkan_fixture_copy_debug_utils_object_name(
    VkDevice, VkObjectType, uint64_t, char *, size_t *);
extern "C" bool WINAPI osvgpu_vulkan_fixture_copy_debug_utils_object_tag(
    VkDevice, VkObjectType, uint64_t, uint64_t, void *, size_t *);
extern "C" void WINAPI osvgpu_vulkan_fixture_queue_begin_label(
    VkQueue, const VkDebugUtilsLabelEXT *);
extern "C" void WINAPI osvgpu_vulkan_fixture_queue_end_label(VkQueue);
extern "C" void WINAPI osvgpu_vulkan_fixture_queue_insert_label(
    VkQueue, const VkDebugUtilsLabelEXT *);
extern "C" void WINAPI osvgpu_vulkan_fixture_cmd_begin_label(
    VkCommandBuffer, const VkDebugUtilsLabelEXT *);
extern "C" void WINAPI osvgpu_vulkan_fixture_cmd_end_label(VkCommandBuffer);
extern "C" void WINAPI osvgpu_vulkan_fixture_cmd_insert_label(
    VkCommandBuffer, const VkDebugUtilsLabelEXT *);
extern "C" uint32_t WINAPI osvgpu_vulkan_fixture_label_stack_depth(
    VkDevice, VkObjectType, uint64_t);
extern "C" bool WINAPI osvgpu_vulkan_fixture_copy_label_event(
    VkDevice, VkObjectType, uint64_t, uint32_t, uint32_t *, char *, size_t *, float [4]);
extern "C" uint32_t WINAPI osvgpu_vulkan_fixture_queue_label_suppressed_depth(VkQueue);
extern "C" uint32_t WINAPI osvgpu_vulkan_fixture_cmd_label_suppressed_depth(VkCommandBuffer);
extern "C" bool WINAPI osvgpu_vulkan_fixture_copy_queue_active_label(
    VkQueue, uint32_t, char *, size_t *, float [4]);
extern "C" bool osvgpu_vulkan_fixture_device_lock_available(VkDevice);
extern "C" bool osvgpu_vulkan_fixture_copy_descriptor_payload(VkDevice,
    VkDescriptorSet, uint32_t, uint32_t, VkDescriptorType *, void *, size_t *);
extern "C" bool osvgpu_vulkan_fixture_execute_push_constants(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_push_constant_state(VkCommandBuffer,
    VkShaderStageFlagBits, uint32_t, uint32_t, void *);
extern "C" void WINAPI osvgpu_vulkan_test_push_constants2_khr(
    VkCommandBuffer, const VkPushConstantsInfo *);
extern "C" void WINAPI osvgpu_vulkan_test_push_constants2_core(
    VkCommandBuffer, const VkPushConstantsInfo *);

static constexpr LUID luid{0x12ab3456, -37};
static constexpr LUID second_luid{0x12ab4567, -37};
static bool fixture_multi_adapter;
static bool fixture_hide_second_adapter;
static bool fixture_fail_first_probe;
static bool fixture_fail_second_probe;
static bool fixture_distinct_discovery_luids;
static bool fixture_fail_after_distinct_luid;
static uint32_t fixture_distinct_discovery_luid_index;
static uint32_t fixture_distinct_discovery_success_luid;
static uint32_t fixture_discovery_probe_calls;
static D3DKMT_HANDLE fixture_adapter_handle = 11;
static D3DKMT_HANDLE fixture_device_handle = 22;
static D3DKMT_HANDLE fixture_context_handle = 33;
static uint32_t fixture_discovery_failure_index = ~uint32_t(0);
static uint32_t fixture_discovery_adapter_calls;
static void discovery_checkpoint(const char *name)
{
    std::fprintf(stderr, "DISCOVERY CHECKPOINT: %s\n", name);
    std::fflush(stderr);
}
static std::string trace;
static char fail;
static char invalid_teardown;
static char missing_handle;
static bool wrong_identity;
static UINT allocation_slots = 2;
static bool fail_cleanup;
static bool disable_copy, short_context, bad_readback, skip_signal, busy_destination;
// The adapter reports a graphics miniport. Sampler and image view lifetimes
// need a graphics or compute queue to be valid usage.
static bool fixture_graphics_capable;
static osvgpu_wddm_buffer_copy command;
static D3DDDI_ALLOCATIONLIST refs[2];
static osvgpu_wddm_buffer_copy command_next, command_final;
static D3DDDI_ALLOCATIONLIST refs_next[2], refs_final[2];
static osvgpu_wddm_buffer_copy *active_command = &command;
static D3DDDI_ALLOCATIONLIST *active_refs = refs;
static UINT render_round;
static bool short_next_buffers;
static UINT expected_source_offset, expected_destination_offset;
static UINT expected_copy_bytes = osvgpu_probe_buffer_bytes;
static bool simulate_ranged_copy;
static HANDLE timeline_render_entered, timeline_render_release;
static volatile LONG timeline_render_count;
static bool fail_module_pin;
static UINT module_pin_attempts;
static unsigned char cpu_mapping[osvgpu_probe_buffer_bytes];
static const void *backing_pages[2];
// A blit executes through a third, staging allocation. Handle 46 while the
// deferred blit test asks for it.
static bool expect_blit_staging;
static const unsigned char *blit_staging_page;
static unsigned blit_staging_creates, blit_staging_destroys, blit_staging_renders;
struct device_allocator_state {
    UINT allocated, freed, cache_scope_allocated;
    VkDevice lock_probe_device;
    UINT callbacks_under_device_lock;
    void *reuse_address;
    bool reuse_enabled;
    size_t first_allocation_size;
    size_t reuse_size;
    void *reuse_target;
};
static bool buffer_api_mode, fail_buffer_destroy, invalid_buffer_destroy, partial_buffer_create;
static UINT fail_buffer_create_at_count;
static bool fail_device_allocation;
static int device_allocation_fail_countdown = -1;
struct api_resource { D3DKMT_HANDLE handle; unsigned char *backing; UINT bytes; uint64_t gpu_virtual_address; bool live; };
static api_resource api_resources[64];
static UINT api_resource_count;
struct api_expected_copy { UINT source_offset, destination_offset, bytes; };
static api_expected_copy api_expected_copies[256];
static UINT api_expected_copy_count, api_expected_copy_index;
static bool copy2_payload_mode;
struct copy2_payload_expectation {
    VkDeviceSize source_offset, destination_offset;
    UINT bytes;
};
static copy2_payload_expectation copy2_payload_expected[16];
static UINT copy2_payload_count, copy2_payload_index;
struct event_thread_args {
    VkDevice device;
    VkEvent event;
    PFN_vkSetEvent set;
    PFN_vkResetEvent reset;
    PFN_vkGetEventStatus get;
    volatile LONG done;
    volatile LONG failures;
};

struct timeline_signal_thread_args {
    VkDevice device;
    VkSemaphore semaphore;
    PFN_vkSignalSemaphoreKHR signal;
    VkResult result;
    uint64_t value;
};

static DWORD WINAPI timeline_signal_thread(void *context)
{
    auto *args = static_cast<timeline_signal_thread_args *>(context);
    Sleep(10);
    VkSemaphoreSignalInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    info.semaphore = args->semaphore;
    info.value = args->value;
    args->result = args->signal(args->device, &info);
    return 0;
}

static DWORD WINAPI event_writer_thread(void *context)
{
    auto *args = static_cast<event_thread_args *>(context);
    for (unsigned i = 0; i < 20000; ++i) {
        if (args->set(args->device, args->event) != VK_SUCCESS ||
            args->reset(args->device, args->event) != VK_SUCCESS)
            InterlockedIncrement(&args->failures);
    }
    InterlockedExchange(&args->done, 1);
    return 0;
}

static DWORD WINAPI event_reader_thread(void *context)
{
    auto *args = static_cast<event_thread_args *>(context);
    do {
        const VkResult status = args->get(args->device, args->event);
        if (status != VK_EVENT_SET && status != VK_EVENT_RESET)
            InterlockedIncrement(&args->failures);
    } while (!InterlockedCompareExchange(&args->done, 0, 0));
    return 0;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_queue_submit2(
    VkQueue, uint32_t, const VkSubmitInfo2 *, VkFence);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_queue_submit2_khr(
    VkQueue, uint32_t, const VkSubmitInfo2KHR *, VkFence);

// Invalid and refused global priority requests, fixture only.
static void test_global_priority_requests(VkPhysicalDevice physical,
    PFN_vkCreateDevice create, PFN_vkDestroyDevice destroy)
{
    const float priority = 1.0f;
    const auto attempt = [&](std::vector<const char *> names, const void *queue_chain,
        const void *device_chain) {
        VkDeviceQueueCreateInfo queue{};
        queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue.pNext = queue_chain;
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;
        VkDeviceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        info.pNext = device_chain;
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue;
        info.enabledExtensionCount = static_cast<uint32_t>(names.size());
        info.ppEnabledExtensionNames = names.data();
        VkDevice device = VK_NULL_HANDLE;
        const VkResult result = create(physical, &info, nullptr, &device);
        assert((result == VK_SUCCESS) == (device != VK_NULL_HANDLE));
        if (device) destroy(device, nullptr);
        return result;
    };
    VkDeviceQueueGlobalPriorityCreateInfoKHR request{};
    request.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR;
    request.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
    const std::vector<const char *> ext{VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME};
    const std::vector<const char *> khr{VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME};
    assert(attempt(ext, &request, nullptr) == VK_SUCCESS);
    assert(attempt(khr, &request, nullptr) == VK_SUCCESS);
    request.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR;
    assert(attempt(ext, &request, nullptr) == VK_ERROR_NOT_PERMITTED_KHR);
    // Without either extension the structure does not apply and is skipped.
    assert(attempt({}, &request, nullptr) == VK_SUCCESS);
    request.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR;
    assert(attempt(khr, &request, nullptr) == VK_ERROR_NOT_PERMITTED_KHR);
    request.globalPriority = static_cast<VkQueueGlobalPriorityKHR>(300);
    assert(attempt(ext, &request, nullptr) != VK_SUCCESS);
    // Unknown structures are skipped, before and after the priority, which is
    // still read past them.
    VkBaseInStructure unknown{static_cast<VkStructureType>(0x7ffe0001), nullptr};
    assert(attempt({}, &unknown, nullptr) == VK_SUCCESS);
    assert(attempt(ext, &unknown, nullptr) == VK_SUCCESS);
    request.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
    request.pNext = &unknown;
    assert(attempt(ext, &request, nullptr) == VK_SUCCESS);
    request.pNext = nullptr;
    request.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR;
    unknown.pNext = reinterpret_cast<const VkBaseInStructure *>(&request);
    assert(attempt(ext, &unknown, nullptr) == VK_ERROR_NOT_PERMITTED_KHR);
    // A looping chain is refused.
    request.pNext = &unknown;
    assert(attempt(ext, &unknown, nullptr) == VK_ERROR_FEATURE_NOT_PRESENT);
    request.pNext = nullptr;
    unknown.pNext = nullptr;
    // The query extension needs the EXT priority extension, and the feature an
    // extension that defines it.
    assert(attempt({VK_EXT_GLOBAL_PRIORITY_QUERY_EXTENSION_NAME}, nullptr, nullptr) !=
        VK_SUCCESS);
    const VkPhysicalDeviceGlobalPriorityQueryFeaturesKHR feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GLOBAL_PRIORITY_QUERY_FEATURES_KHR, nullptr, VK_TRUE};
    assert(attempt({}, nullptr, &feature) != VK_SUCCESS);
    assert(attempt(ext, nullptr, &feature) != VK_SUCCESS);
    assert(attempt(khr, nullptr, &feature) == VK_SUCCESS);
    assert(attempt({VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME,
        VK_EXT_GLOBAL_PRIORITY_QUERY_EXTENSION_NAME}, nullptr, &feature) == VK_SUCCESS);
}

static void test_timeline_host_semaphores(PFN_vkGetInstanceProcAddr gipa,
    VkInstance instance, VkPhysicalDevice physical, VkDeviceQueueCreateInfo *queue_info,
    PFN_vkCreateDevice create_device, PFN_vkDestroyDevice destroy_device)
{
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    assert(gdpa && gipa(instance, "vkGetSemaphoreCounterValueKHR") &&
        gipa(instance, "vkSignalSemaphoreKHR") && gipa(instance, "vkWaitSemaphoresKHR"));
    const auto get_features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
        gipa(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    assert(get_features2);
    VkPhysicalDeviceTimelineSemaphoreFeatures supported{};
    supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &supported;
    get_features2(physical, &features);
    assert(supported.timelineSemaphore == VK_TRUE);
    VkPhysicalDeviceSynchronization2Features supported_sync2{};
    supported_sync2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES;
    supported_sync2.synchronization2 = VK_TRUE;
    features.pNext = &supported_sync2;
    get_features2(physical, &features);
    // vulkan/synchronization2.inc: offered with graphics. This test's device
    // never enables it, so its device commands stay unresolved below; instance
    // lookup follows what the adapter offers.
    const VkBool32 offers_sync2 = supported_sync2.synchronization2;

    const char *timeline_extension[] = { VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
        VK_KHR_MAINTENANCE1_EXTENSION_NAME };
    VkPhysicalDeviceTimelineSemaphoreFeatures enabled{};
    enabled.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
    enabled.timelineSemaphore = VK_TRUE;
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pNext = &enabled;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = queue_info;
    info.enabledExtensionCount = 2;
    info.ppEnabledExtensionNames = timeline_extension;
    VkDevice rejected{};
    VkDeviceCreateInfo no_extension = info;
    no_extension.enabledExtensionCount = 0;
    no_extension.ppEnabledExtensionNames = nullptr;
    assert(create_device(physical, &no_extension, nullptr, &rejected) ==
        VK_ERROR_EXTENSION_NOT_PRESENT && !rejected);
    VkDeviceCreateInfo extension_without_feature = info;
    extension_without_feature.pNext = nullptr;
    assert(create_device(physical, &extension_without_feature, nullptr, &rejected) ==
        VK_SUCCESS && rejected);
    assert(gdpa(rejected, "vkGetSemaphoreCounterValueKHR") &&
        gdpa(rejected, "vkSignalSemaphoreKHR") && gdpa(rejected, "vkWaitSemaphoresKHR"));
    assert(!gdpa(rejected, "vkQueueSubmit2") && !gdpa(rejected, "vkQueueSubmit2KHR"));
    const auto rejected_create = reinterpret_cast<PFN_vkCreateSemaphore>(
        gdpa(rejected, "vkCreateSemaphore"));
    VkSemaphoreTypeCreateInfo rejected_type{};
    rejected_type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    rejected_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo rejected_info{};
    rejected_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    rejected_info.pNext = &rejected_type;
    VkSemaphore rejected_semaphore{};
    assert(rejected_create && rejected_create(rejected, &rejected_info, nullptr,
        &rejected_semaphore) == VK_ERROR_FEATURE_NOT_PRESENT && !rejected_semaphore);
    destroy_device(rejected, nullptr);
    VkDeviceCreateInfo neither = no_extension;
    neither.pNext = nullptr;
    assert(create_device(physical, &neither, nullptr, &rejected) == VK_SUCCESS && rejected);
    assert(!gdpa(rejected, "vkGetSemaphoreCounterValueKHR") &&
        !gdpa(rejected, "vkSignalSemaphoreKHR") && !gdpa(rejected, "vkWaitSemaphoresKHR"));
    destroy_device(rejected, nullptr);
    VkDevice device{};
    assert(create_device(physical, &info, nullptr, &device) == VK_SUCCESS && device);
    const auto create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(
        gdpa(device, "vkCreateSemaphore"));
    const auto destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(
        gdpa(device, "vkDestroySemaphore"));
    const auto get_counter = reinterpret_cast<PFN_vkGetSemaphoreCounterValueKHR>(
        gdpa(device, "vkGetSemaphoreCounterValueKHR"));
    const auto signal = reinterpret_cast<PFN_vkSignalSemaphoreKHR>(
        gdpa(device, "vkSignalSemaphoreKHR"));
    const auto wait = reinterpret_cast<PFN_vkWaitSemaphoresKHR>(
        gdpa(device, "vkWaitSemaphoresKHR"));
    const auto queue_submit = reinterpret_cast<PFN_vkQueueSubmit>(
        gdpa(device, "vkQueueSubmit"));
    const auto queue_submit2 = osvgpu_vulkan_fixture_queue_submit2_khr;
    const auto queue_submit2_core = osvgpu_vulkan_fixture_queue_submit2;
    assert(create_semaphore && destroy_semaphore && get_counter && signal && wait && queue_submit);
    assert(!gdpa(device, "vkQueueSubmit2") && !gdpa(device, "vkQueueSubmit2KHR"));
    assert(!gipa(instance, "vkQueueSubmit2") &&
        !gipa(instance, "vkQueueSubmit2KHR") == !offers_sync2);

    VkSemaphoreTypeCreateInfo type{};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 5;
    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    semaphore_info.pNext = &type;
    VkSemaphore first{}, second{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &first) == VK_SUCCESS && first);
    type.initialValue = 0;
    assert(create_semaphore(device, &semaphore_info, nullptr, &second) == VK_SUCCESS && second);
    uint64_t value = 0;
    assert(get_counter(device, first, &value) == VK_SUCCESS && value == 5);
    VkSemaphoreSignalInfo signal_info{};
    signal_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    signal_info.semaphore = first;
    signal_info.value = 5;
    assert(signal(device, &signal_info) == VK_ERROR_VALIDATION_FAILED);
    signal_info.value = 4;
    assert(signal(device, &signal_info) == VK_ERROR_VALIDATION_FAILED);
    signal_info.value = 6;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    assert(get_counter(device, first, &value) == VK_SUCCESS && value == 6);

    VkSemaphore semaphores[] = { first, second };
    uint64_t values[] = { 7, 2 };
    VkSemaphoreWaitInfo wait_info{};
    wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wait_info.semaphoreCount = 2;
    wait_info.pSemaphores = semaphores;
    wait_info.pValues = values;
    assert(wait(device, &wait_info, 0) == VK_TIMEOUT);
    const ULONGLONG timeout_start = GetTickCount64();
    assert(wait(device, &wait_info, 20000000ull) == VK_TIMEOUT);
    assert(GetTickCount64() - timeout_start >= 20);
    wait_info.flags = VK_SEMAPHORE_WAIT_ANY_BIT;
    values[0] = 6;
    assert(wait(device, &wait_info, 0) == VK_SUCCESS);
    wait_info.flags = 0;
    values[0] = 7;
    assert(wait(device, &wait_info, 0) == VK_TIMEOUT);
    signal_info.semaphore = second;
    signal_info.value = 2;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    values[0] = 6;
    assert(wait(device, &wait_info, 0) == VK_SUCCESS);

    values[0] = 9;
    values[1] = 0;
    timeline_signal_thread_args thread_args{ device, first, signal, VK_ERROR_UNKNOWN, 9 };
    HANDLE thread = CreateThread(nullptr, 0, timeline_signal_thread, &thread_args, 0, nullptr);
    assert(thread);
    wait_info.semaphoreCount = 1;
    wait_info.pSemaphores = &semaphores[0];
    wait_info.pValues = values;
    assert(wait(device, &wait_info, 1000000000ull) == VK_SUCCESS);
    assert(WaitForSingleObject(thread, 30000) == WAIT_OBJECT_0 &&
        thread_args.result == VK_SUCCESS);
    CloseHandle(thread);
    assert(get_counter(device, first, &value) == VK_SUCCESS && value == 9);

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &first;
    VkQueue queue{};
    reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(device, "vkGetDeviceQueue"))(
        device, 0, 0, &queue);
    assert(queue && queue_submit(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    VkSemaphoreSubmitInfo sync2_signal{};
    sync2_signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    sync2_signal.semaphore = second;
    sync2_signal.value = 3;
    sync2_signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 sync2_submit{};
    sync2_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    sync2_submit.signalSemaphoreInfoCount = 1;
    sync2_submit.pSignalSemaphoreInfos = &sync2_signal;
    assert(queue_submit2(queue, 1, &sync2_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(get_counter(device, second, &value) == VK_SUCCESS && value == 3);
    VkSemaphoreSubmitInfo sync2_wait = sync2_signal;
    sync2_wait.value = 3;
    sync2_wait.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    sync2_submit.signalSemaphoreInfoCount = 0;
    sync2_submit.pSignalSemaphoreInfos = nullptr;
    sync2_submit.waitSemaphoreInfoCount = 1;
    sync2_submit.pWaitSemaphoreInfos = &sync2_wait;
    assert(queue_submit2(queue, 1, &sync2_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    sync2_signal.value = 4;
    sync2_wait.value = 4;
    VkSubmitInfo2 future_batches[2]{};
    future_batches[0].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    future_batches[0].signalSemaphoreInfoCount = 1;
    future_batches[0].pSignalSemaphoreInfos = &sync2_signal;
    future_batches[1].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    future_batches[1].waitSemaphoreInfoCount = 1;
    future_batches[1].pWaitSemaphoreInfos = &sync2_wait;
    assert(queue_submit2(queue, 2, future_batches, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(get_counter(device, second, &value) == VK_SUCCESS && value == 4);
    sync2_signal.value = 5;
    sync2_submit.waitSemaphoreInfoCount = 0;
    sync2_submit.pWaitSemaphoreInfos = nullptr;
    sync2_submit.signalSemaphoreInfoCount = 1;
    sync2_submit.pSignalSemaphoreInfos = &sync2_signal;
    assert(queue_submit2(queue, 1, &sync2_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(get_counter(device, second, &value) == VK_SUCCESS && value == 5);
    sync2_submit.signalSemaphoreInfoCount = 0;
    sync2_submit.pSignalSemaphoreInfos = nullptr;
    sync2_submit.waitSemaphoreInfoCount = 1;
    sync2_submit.pWaitSemaphoreInfos = &sync2_wait;
    sync2_wait.stageMask = UINT64_C(1) << 63;
    assert(queue_submit2(queue, 1, &sync2_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(get_counter(device, second, &value) == VK_SUCCESS && value == 5);
    sync2_wait.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    sync2_wait.deviceIndex = 1;
    assert(queue_submit2(queue, 1, &sync2_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    sync2_wait.deviceIndex = 0;
    sync2_submit.flags = VK_SUBMIT_PROTECTED_BIT;
    assert(queue_submit2(queue, 1, &sync2_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    sync2_submit.flags = 0;
    assert(get_counter(device, second, &value) == VK_SUCCESS && value == 5);
    sync2_signal.value = 6;
    sync2_submit.waitSemaphoreInfoCount = 0;
    sync2_submit.pWaitSemaphoreInfos = nullptr;
    sync2_submit.signalSemaphoreInfoCount = 1;
    sync2_submit.pSignalSemaphoreInfos = &sync2_signal;
    assert(queue_submit2_core(queue, 1, &sync2_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(get_counter(device, second, &value) == VK_SUCCESS && value == 6);
    sync2_wait.value = 6;
    sync2_wait.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    sync2_submit.signalSemaphoreInfoCount = 0;
    sync2_submit.pSignalSemaphoreInfos = nullptr;
    sync2_submit.waitSemaphoreInfoCount = 1;
    sync2_submit.pWaitSemaphoreInfos = &sync2_wait;
    assert(queue_submit2_core(queue, 1, &sync2_submit, VK_NULL_HANDLE) == VK_SUCCESS);

    // A command-bearing timeline submit owns its command and resources while
    // deferred. The same-thread host signal must run the existing executor only
    // after the wait becomes ready, and retire its fence after exact readback.
    auto *deferred_source = static_cast<unsigned char *>(VirtualAlloc(nullptr,
        osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto *deferred_destination = static_cast<unsigned char *>(VirtualAlloc(nullptr,
        osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    assert(deferred_source && deferred_destination);
    for (uint32_t i = 0; i < osvgpu_probe_buffer_bytes; ++i)
        deferred_source[i] = static_cast<unsigned char>((i * 37u + 11u) & 0xffu);
    std::memset(deferred_destination, 0xa5, osvgpu_probe_buffer_bytes);
    VkBuffer deferred_buffers[2]{};
    assert(osvgpu_vulkan_fixture_attach_buffers(device, deferred_source,
        deferred_destination, &deferred_buffers[0], &deferred_buffers[1]) == STATUS_SUCCESS);
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(device, "vkCreateCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(device, "vkAllocateCommandBuffers"));
    const auto begin_command = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        gdpa(device, "vkBeginCommandBuffer"));
    const auto copy_buffer = reinterpret_cast<PFN_vkCmdCopyBuffer>(
        gdpa(device, "vkCmdCopyBuffer"));
    const auto end_command = reinterpret_cast<PFN_vkEndCommandBuffer>(
        gdpa(device, "vkEndCommandBuffer"));
    const auto create_deferred_fence = reinterpret_cast<PFN_vkCreateFence>(
        gdpa(device, "vkCreateFence"));
    const auto deferred_fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(
        gdpa(device, "vkGetFenceStatus"));
    assert(create_pool && allocate_commands && begin_command && copy_buffer &&
        end_command && create_deferred_fence && deferred_fence_status);
    VkCommandPoolCreateInfo deferred_pool_info{};
    deferred_pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool deferred_pool{};
    assert(create_pool(device, &deferred_pool_info, nullptr, &deferred_pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo deferred_allocate{};
    deferred_allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    deferred_allocate.commandPool = deferred_pool;
    deferred_allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    deferred_allocate.commandBufferCount = 1;
    VkCommandBuffer deferred_command{};
    assert(allocate_commands(device, &deferred_allocate, &deferred_command) == VK_SUCCESS);
    VkCommandBufferBeginInfo deferred_begin{};
    deferred_begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    assert(begin_command(deferred_command, &deferred_begin) == VK_SUCCESS);
    const VkBufferCopy deferred_region{0, 0, 64};
    copy_buffer(deferred_command, deferred_buffers[0], deferred_buffers[1], 1,
        &deferred_region);
    assert(end_command(deferred_command) == VK_SUCCESS);
    VkSemaphore deferred_wait{}, deferred_done{};
    type.initialValue = 0;
    assert(create_semaphore(device, &semaphore_info, nullptr, &deferred_wait) == VK_SUCCESS);
    assert(create_semaphore(device, &semaphore_info, nullptr, &deferred_done) == VK_SUCCESS);
    VkFence deferred_command_fence{};
    VkFenceCreateInfo deferred_fence_info{};
    deferred_fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr,
        &deferred_command_fence) == VK_SUCCESS);
    const uint64_t deferred_wait_value = 1, deferred_signal_value = 1;
    VkTimelineSemaphoreSubmitInfo deferred_command_timeline{};
    deferred_command_timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    deferred_command_timeline.waitSemaphoreValueCount = 1;
    deferred_command_timeline.pWaitSemaphoreValues = &deferred_wait_value;
    deferred_command_timeline.signalSemaphoreValueCount = 1;
    deferred_command_timeline.pSignalSemaphoreValues = &deferred_signal_value;
    const VkPipelineStageFlags deferred_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo deferred_command_submit{};
    deferred_command_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    deferred_command_submit.pNext = &deferred_command_timeline;
    deferred_command_submit.waitSemaphoreCount = 1;
    deferred_command_submit.pWaitSemaphores = &deferred_wait;
    deferred_command_submit.pWaitDstStageMask = &deferred_stage;
    deferred_command_submit.commandBufferCount = 1;
    deferred_command_submit.pCommandBuffers = &deferred_command;
    deferred_command_submit.signalSemaphoreCount = 1;
    deferred_command_submit.pSignalSemaphores = &deferred_done;
    assert(queue_submit(queue, 1, &deferred_command_submit,
        deferred_command_fence) == VK_SUCCESS);
    assert(deferred_fence_status(device, deferred_command_fence) == VK_NOT_READY);
    for (uint32_t i = 0; i < 64; ++i) assert(deferred_destination[i] == 0xa5);
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    signal_info.semaphore = deferred_wait;
    signal_info.value = 1;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    assert(deferred_fence_status(device, deferred_command_fence) == VK_SUCCESS);
    assert(std::memcmp(deferred_destination, deferred_source, 64) == 0);
    uint64_t deferred_done_value = 0;
    assert(get_counter(device, deferred_done, &deferred_done_value) == VK_SUCCESS &&
        deferred_done_value == 1);
    simulate_ranged_copy = false;
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    std::puts("PASS deferred timeline command submit: no early execution, exact copy, and fence retirement");

    VkCommandBufferSubmitInfo sync2_command{};
    sync2_command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    sync2_command.commandBuffer = deferred_command;
    sync2_command.deviceMask = 1;
    VkSubmitInfo2 sync2_command_submit{};
    sync2_command_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    sync2_command_submit.commandBufferInfoCount = 1;
    sync2_command_submit.pCommandBufferInfos = &sync2_command;
    VkFence sync2_fence{};
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr, &sync2_fence) == VK_SUCCESS);
    std::memset(deferred_destination, 0x5a, 64);
    VkSemaphoreSubmitInfo allocation_wait{};
    allocation_wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    allocation_wait.semaphore = deferred_wait;
    allocation_wait.value = 1;
    allocation_wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo allocation_signal = allocation_wait;
    allocation_signal.semaphore = deferred_done;
    allocation_signal.value = 2;
    auto allocation_submit = sync2_command_submit;
    allocation_submit.waitSemaphoreInfoCount = 1;
    allocation_submit.pWaitSemaphoreInfos = &allocation_wait;
    allocation_submit.signalSemaphoreInfoCount = 1;
    allocation_submit.pSignalSemaphoreInfos = &allocation_signal;
    // Two batch arrays, three wait arrays, a command array and two signal arrays.
    for (int failure = 0; failure < 8; ++failure) {
        osvgpu_vulkan_fixture_fail_submit_allocation_after(failure);
        assert(queue_submit2(queue, 1, &allocation_submit, sync2_fence) ==
            VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(deferred_fence_status(device, sync2_fence) == VK_NOT_READY);
        assert(get_counter(device, deferred_done, &deferred_done_value) == VK_SUCCESS &&
            deferred_done_value == 1);
        for (uint32_t i = 0; i < 64; ++i) assert(deferred_destination[i] == 0x5a);
    }
    osvgpu_vulkan_fixture_fail_submit_allocation_after(-1);
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    assert(queue_submit2(queue, 1, &sync2_command_submit, sync2_fence) == VK_SUCCESS);
    assert(deferred_fence_status(device, sync2_fence) == VK_SUCCESS &&
        std::memcmp(deferred_destination, deferred_source, 64) == 0);
    const auto destroy_sync2_fence = reinterpret_cast<PFN_vkDestroyFence>(
        gdpa(device, "vkDestroyFence"));
    assert(destroy_sync2_fence);
    destroy_sync2_fence(device, sync2_fence, nullptr);
    simulate_ranged_copy = false;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;

    // Park the sole executor inside its first WDDM render callback. A second
    // host signal on an unrelated timeline semaphore must return without
    // entering the same FIFO head a second time.
    const auto destroy_deferred_fence = reinterpret_cast<PFN_vkDestroyFence>(
        gdpa(device, "vkDestroyFence"));
    assert(destroy_deferred_fence);
    VkFence concurrent_fence{};
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr,
        &concurrent_fence) == VK_SUCCESS);
    const uint64_t concurrent_wait_value = 2, concurrent_signal_value = 2;
    deferred_command_timeline.pWaitSemaphoreValues = &concurrent_wait_value;
    deferred_command_timeline.pSignalSemaphoreValues = &concurrent_signal_value;
    std::memset(deferred_destination, 0x5a, 64);
    assert(queue_submit(queue, 1, &deferred_command_submit, concurrent_fence) == VK_SUCCESS);
    timeline_render_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    timeline_render_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(timeline_render_entered && timeline_render_release);
    InterlockedExchange(&timeline_render_count, 0);
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    timeline_signal_thread_args first_drainer{device, deferred_wait, signal,
        VK_ERROR_UNKNOWN, 2};
    HANDLE first_drainer_thread = CreateThread(nullptr, 0,
        timeline_signal_thread, &first_drainer, 0, nullptr);
    assert(first_drainer_thread && WaitForSingleObject(timeline_render_entered,
        30000) == WAIT_OBJECT_0);
    VkSemaphore unrelated_signal{};
    assert(create_semaphore(device, &semaphore_info, nullptr,
        &unrelated_signal) == VK_SUCCESS);
    timeline_signal_thread_args concurrent_signaler{device, unrelated_signal,
        signal, VK_ERROR_UNKNOWN, 1};
    HANDLE concurrent_signal_thread = CreateThread(nullptr, 0,
        timeline_signal_thread, &concurrent_signaler, 0, nullptr);
    assert(concurrent_signal_thread);
    const DWORD concurrent_returned = WaitForSingleObject(concurrent_signal_thread, 1000);
    assert(deferred_fence_status(device, concurrent_fence) == VK_NOT_READY);
    assert(SetEvent(timeline_render_release));
    assert(WaitForSingleObject(first_drainer_thread, 30000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(concurrent_signal_thread, 30000) == WAIT_OBJECT_0);
    assert(concurrent_returned == WAIT_OBJECT_0 && first_drainer.result == VK_SUCCESS &&
        concurrent_signaler.result == VK_SUCCESS &&
        InterlockedCompareExchange(&timeline_render_count, 0, 0) == 1);
    assert(deferred_fence_status(device, concurrent_fence) == VK_SUCCESS &&
        osvgpu_vulkan_fixture_pending_occurrences(deferred_command) == 0);
    assert(std::memcmp(deferred_destination, deferred_source, 64) == 0);
    assert(get_counter(device, deferred_done, &deferred_done_value) == VK_SUCCESS &&
        deferred_done_value == 2);
    CloseHandle(first_drainer_thread);
    CloseHandle(concurrent_signal_thread);
    CloseHandle(timeline_render_entered);
    CloseHandle(timeline_render_release);
    timeline_render_entered = timeline_render_release = nullptr;
    simulate_ranged_copy = false;
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    destroy_deferred_fence(device, concurrent_fence, nullptr);
    destroy_semaphore(device, unrelated_signal, nullptr);
    std::puts("PASS timeline queue single drainer: concurrent signal caused one copy and one retirement");

    // Event handles are retained until deferred command retirement. Descriptor
    // bind and push-descriptor commands are explicitly rejected by the deferred
    // path because it has no descriptor ownership contract.
    const auto create_event = reinterpret_cast<PFN_vkCreateEvent>(
        gdpa(device, "vkCreateEvent"));
    const auto destroy_event = reinterpret_cast<PFN_vkDestroyEvent>(
        gdpa(device, "vkDestroyEvent"));
    const auto get_event_status = reinterpret_cast<PFN_vkGetEventStatus>(
        gdpa(device, "vkGetEventStatus"));
    assert(create_event && destroy_event && get_event_status);
    VkEventCreateInfo deferred_event_info{};
    deferred_event_info.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    VkEvent deferred_event{};
    assert(create_event(device, &deferred_event_info, nullptr,
        &deferred_event) == VK_SUCCESS);
    VkCommandBuffer event_command{};
    assert(allocate_commands(device, &deferred_allocate, &event_command) == VK_SUCCESS);
    assert(begin_command(event_command, &deferred_begin) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_set_event(event_command, deferred_event,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end_command(event_command) == VK_SUCCESS);
    VkSemaphore event_wait_sem{};
    assert(create_semaphore(device, &semaphore_info, nullptr,
        &event_wait_sem) == VK_SUCCESS);
    const uint64_t event_wait_value = 1;
    VkTimelineSemaphoreSubmitInfo event_timeline{};
    event_timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    event_timeline.waitSemaphoreValueCount = 1;
    event_timeline.pWaitSemaphoreValues = &event_wait_value;
    VkSubmitInfo event_submit{};
    event_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    event_submit.pNext = &event_timeline;
    event_submit.waitSemaphoreCount = 1;
    event_submit.pWaitSemaphores = &event_wait_sem;
    event_submit.pWaitDstStageMask = &deferred_stage;
    event_submit.commandBufferCount = 1;
    event_submit.pCommandBuffers = &event_command;
    VkFence event_fence{};
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr,
        &event_fence) == VK_SUCCESS);
    assert(queue_submit(queue, 1, &event_submit, event_fence) == VK_SUCCESS);
    destroy_event(device, deferred_event, nullptr);
    assert(get_event_status(device, deferred_event) == VK_EVENT_RESET);
    signal_info.semaphore = event_wait_sem;
    signal_info.value = 1;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    assert(get_event_status(device, deferred_event) == VK_ERROR_INITIALIZATION_FAILED &&
        deferred_fence_status(device, event_fence) == VK_SUCCESS);
    destroy_deferred_fence(device, event_fence, nullptr);
    destroy_semaphore(device, event_wait_sem, nullptr);
    std::puts("PASS deferred event lifetime: destroy deferred until command retirement");

    // Park the drainer in post-retirement cleanup. A second signal makes the
    // already queued next head ready while ownership is retained. It must be
    // drained by the original owner after cleanup, without a third API call.
    const auto destroy_buffer_api = reinterpret_cast<PFN_vkDestroyBuffer>(
        gdpa(device, "vkDestroyBuffer"));
    const auto create_cleanup_buffer = reinterpret_cast<PFN_vkCreateBuffer>(
        gdpa(device, "vkCreateBuffer"));
    const auto cleanup_buffer_requirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
        gdpa(device, "vkGetBufferMemoryRequirements"));
    const auto cleanup_allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(
        gdpa(device, "vkAllocateMemory"));
    const auto cleanup_free_memory = reinterpret_cast<PFN_vkFreeMemory>(
        gdpa(device, "vkFreeMemory"));
    const auto cleanup_bind_buffer = reinterpret_cast<PFN_vkBindBufferMemory>(
        gdpa(device, "vkBindBufferMemory"));
    const auto cleanup_map_memory = reinterpret_cast<PFN_vkMapMemory>(
        gdpa(device, "vkMapMemory"));
    const auto cleanup_unmap_memory = reinterpret_cast<PFN_vkUnmapMemory>(
        gdpa(device, "vkUnmapMemory"));
    assert(destroy_buffer_api && create_cleanup_buffer && cleanup_buffer_requirements &&
        cleanup_allocate_memory && cleanup_free_memory && cleanup_bind_buffer &&
        cleanup_map_memory && cleanup_unmap_memory);
    const void *saved_backing_pages[2] = {backing_pages[0], backing_pages[1]};
    VkBuffer cleanup_buffers[2]{};
    VkDeviceMemory cleanup_memories[2]{};
    void *cleanup_maps[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        VkBufferCreateInfo cleanup_buffer_info{};
        cleanup_buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        cleanup_buffer_info.size = 64;
        cleanup_buffer_info.usage = i ? VK_BUFFER_USAGE_TRANSFER_DST_BIT :
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        cleanup_buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        assert(create_cleanup_buffer(device, &cleanup_buffer_info, nullptr,
            &cleanup_buffers[i]) == VK_SUCCESS);
        VkMemoryRequirements cleanup_requirements{};
        cleanup_buffer_requirements(device, cleanup_buffers[i], &cleanup_requirements);
        VkMemoryAllocateInfo cleanup_allocation{};
        cleanup_allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        cleanup_allocation.allocationSize = cleanup_requirements.size;
        cleanup_allocation.memoryTypeIndex = 0;
        assert(cleanup_allocate_memory(device, &cleanup_allocation, nullptr,
            &cleanup_memories[i]) == VK_SUCCESS);
        assert(cleanup_bind_buffer(device, cleanup_buffers[i], cleanup_memories[i],
            0) == VK_SUCCESS);
        assert(cleanup_map_memory(device, cleanup_memories[i], 0, 64, 0,
            &cleanup_maps[i]) == VK_SUCCESS);
        std::memset(cleanup_maps[i], i ? 0xa5 : 0x39, 64);
        cleanup_unmap_memory(device, cleanup_memories[i]);
    }
    VkCommandBuffer cleanup_command{};
    assert(allocate_commands(device, &deferred_allocate, &cleanup_command) == VK_SUCCESS);
    assert(begin_command(cleanup_command, &deferred_begin) == VK_SUCCESS);
    const VkBufferCopy cleanup_region{0, 0, 64};
    copy_buffer(cleanup_command, cleanup_buffers[0], cleanup_buffers[1], 1,
        &cleanup_region);
    assert(end_command(cleanup_command) == VK_SUCCESS);
    VkEvent cleanup_event{};
    assert(create_event(device, &deferred_event_info, nullptr, &cleanup_event) == VK_SUCCESS);
    VkCommandBuffer cleanup_event_command{};
    assert(allocate_commands(device, &deferred_allocate, &cleanup_event_command) == VK_SUCCESS);
    assert(begin_command(cleanup_event_command, &deferred_begin) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_set_event(cleanup_event_command, cleanup_event,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end_command(cleanup_event_command) == VK_SUCCESS);
    VkSemaphore cleanup_gate{}, cleanup_pending{}, cleanup_done{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &cleanup_gate) == VK_SUCCESS);
    assert(create_semaphore(device, &semaphore_info, nullptr, &cleanup_pending) == VK_SUCCESS);
    assert(create_semaphore(device, &semaphore_info, nullptr, &cleanup_done) == VK_SUCCESS);
    VkFence cleanup_first_fence{}, cleanup_pending_fence{};
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr,
        &cleanup_first_fence) == VK_SUCCESS);
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr,
        &cleanup_pending_fence) == VK_SUCCESS);
    const uint64_t cleanup_wait_one = 1, cleanup_signal_one = 1;
    VkTimelineSemaphoreSubmitInfo cleanup_timeline{};
    cleanup_timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    cleanup_timeline.waitSemaphoreValueCount = cleanup_timeline.signalSemaphoreValueCount = 1;
    cleanup_timeline.pWaitSemaphoreValues = &cleanup_wait_one;
    cleanup_timeline.pSignalSemaphoreValues = &cleanup_signal_one;
    VkCommandBuffer cleanup_commands[] = {cleanup_command, cleanup_event_command};
    VkSubmitInfo cleanup_submit{};
    cleanup_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    cleanup_submit.pNext = &cleanup_timeline;
    cleanup_submit.waitSemaphoreCount = 1;
    cleanup_submit.pWaitSemaphores = &cleanup_gate;
    cleanup_submit.pWaitDstStageMask = &deferred_stage;
    cleanup_submit.commandBufferCount = 2;
    cleanup_submit.pCommandBuffers = cleanup_commands;
    cleanup_submit.signalSemaphoreCount = 1;
    cleanup_submit.pSignalSemaphores = &cleanup_done;
    assert(queue_submit(queue, 1, &cleanup_submit, cleanup_first_fence) == VK_SUCCESS);
    for (uint32_t i = 0; i < 2; ++i) {
        destroy_buffer_api(device, cleanup_buffers[i], nullptr);
        cleanup_free_memory(device, cleanup_memories[i], nullptr);
    }
    destroy_event(device, cleanup_event, nullptr);
    VkTimelineSemaphoreSubmitInfo pending_timeline{};
    pending_timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    pending_timeline.waitSemaphoreValueCount = 1;
    pending_timeline.pWaitSemaphoreValues = &cleanup_wait_one;
    VkSubmitInfo pending_submit{};
    pending_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    pending_submit.pNext = &pending_timeline;
    pending_submit.waitSemaphoreCount = 1;
    pending_submit.pWaitSemaphores = &cleanup_pending;
    pending_submit.pWaitDstStageMask = &deferred_stage;
    assert(queue_submit(queue, 1, &pending_submit, cleanup_pending_fence) == VK_SUCCESS);
    HANDLE cleanup_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE cleanup_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(cleanup_entered && cleanup_release);
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    osvgpu_vulkan_fixture_timeline_cleanup_observer(cleanup_entered, cleanup_release);
    timeline_signal_thread_args cleanup_first_signal{device, cleanup_gate, signal,
        VK_ERROR_UNKNOWN, 1};
    HANDLE cleanup_first_thread = CreateThread(nullptr, 0, timeline_signal_thread,
        &cleanup_first_signal, 0, nullptr);
    assert(cleanup_first_thread && WaitForSingleObject(cleanup_entered, 30000) == WAIT_OBJECT_0);
    assert(osvgpu_vulkan_fixture_resource_live(device, cleanup_buffers[0],
        VK_NULL_HANDLE, cleanup_event));
    assert(osvgpu_vulkan_fixture_resource_live(device, cleanup_buffers[1],
        VK_NULL_HANDLE, cleanup_event));
    timeline_signal_thread_args cleanup_second_signal{device, cleanup_pending, signal,
        VK_ERROR_UNKNOWN, 1};
    HANDLE cleanup_second_thread = CreateThread(nullptr, 0, timeline_signal_thread,
        &cleanup_second_signal, 0, nullptr);
    assert(cleanup_second_thread && WaitForSingleObject(cleanup_second_thread,
        30000) == WAIT_OBJECT_0 && cleanup_second_signal.result == VK_SUCCESS);
    assert(deferred_fence_status(device, cleanup_pending_fence) == VK_NOT_READY);
    assert(SetEvent(cleanup_release));
    assert(WaitForSingleObject(cleanup_first_thread, 30000) == WAIT_OBJECT_0 &&
        cleanup_first_signal.result == VK_SUCCESS);
    assert(deferred_fence_status(device, cleanup_first_fence) == VK_SUCCESS &&
        deferred_fence_status(device, cleanup_pending_fence) == VK_SUCCESS);
    assert(!osvgpu_vulkan_fixture_resource_live(device, cleanup_buffers[0],
        VK_NULL_HANDLE, cleanup_event));
    assert(!osvgpu_vulkan_fixture_resource_live(device, cleanup_buffers[1],
        VK_NULL_HANDLE, cleanup_event));
    osvgpu_vulkan_fixture_timeline_cleanup_observer(nullptr, nullptr);
    backing_pages[0] = saved_backing_pages[0];
    backing_pages[1] = saved_backing_pages[1];
    simulate_ranged_copy = false;
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    CloseHandle(cleanup_first_thread);
    CloseHandle(cleanup_second_thread);
    CloseHandle(cleanup_entered);
    CloseHandle(cleanup_release);
    destroy_deferred_fence(device, cleanup_first_fence, nullptr);
    destroy_deferred_fence(device, cleanup_pending_fence, nullptr);
    destroy_semaphore(device, cleanup_gate, nullptr);
    destroy_semaphore(device, cleanup_pending, nullptr);
    destroy_semaphore(device, cleanup_done, nullptr);
    std::puts("PASS timeline cleanup ownership: concurrent ready signal drained after cleanup; resources freed once");

    // Binary-only sides ignore the timeline value counts and value slots.
    // Exercise the public queue-submit entry point with a signal then wait.
    type.semaphoreType = VK_SEMAPHORE_TYPE_BINARY;
    type.initialValue = 0;
    semaphore_info.pNext = nullptr;
    VkSemaphore binary{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &binary) ==
        VK_SUCCESS && binary);
    VkTimelineSemaphoreSubmitInfo binary_values{};
    binary_values.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    // A zero value count is legal here even though each binary side has one
    // semaphore; the value array is unused without a timeline semaphore.
    submit.pNext = &binary_values;
    submit.pSignalSemaphores = &binary;
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    const VkPipelineStageFlags transfer_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &binary;
    submit.pWaitDstStageMask = &transfer_stage;
    submit.signalSemaphoreCount = 0;
    submit.pSignalSemaphores = nullptr;
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);

    // A mixed signal side enforces its total count because it contains a
    // timeline semaphore, while the binary slot's value is ignored.
    VkSemaphore mixed_signals[] = { binary, first };
    uint64_t mixed_values[] = { UINT64_MAX, 12 };
    VkTimelineSemaphoreSubmitInfo mixed_timeline{};
    mixed_timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    mixed_timeline.signalSemaphoreValueCount = 2;
    mixed_timeline.pSignalSemaphoreValues = mixed_values;
    submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.pNext = &mixed_timeline;
    submit.signalSemaphoreCount = 2;
    submit.pSignalSemaphores = mixed_signals;
    osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(0);
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    mixed_timeline.signalSemaphoreValueCount = 1;
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    mixed_timeline.signalSemaphoreValueCount = 2;
    osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(-1);
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(get_counter(device, first, &value) == VK_SUCCESS && value == 12);

    // Put each unused binary value on an inaccessible page. Any read of it
    // faults; the timeline value occupies the next, readable page.
    SYSTEM_INFO page_info{};
    GetSystemInfo(&page_info);
    const SIZE_T page = page_info.dwPageSize;
    auto *wait_pages = static_cast<unsigned char *>(VirtualAlloc(nullptr, page * 2,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto *signal_pages = static_cast<unsigned char *>(VirtualAlloc(nullptr, page * 2,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    assert(wait_pages && signal_pages);
    auto *wait_guarded = reinterpret_cast<uint64_t *>(wait_pages + page) - 1;
    auto *signal_guarded = reinterpret_cast<uint64_t *>(signal_pages + page) - 1;
    wait_guarded[1] = 41;
    signal_guarded[1] = 73;
    DWORD old_protect;
    assert(VirtualProtect(wait_pages, page, PAGE_NOACCESS, &old_protect));
    assert(VirtualProtect(signal_pages, page, PAGE_NOACCESS, &old_protect));
    VkSemaphore observed_semaphores[] = { binary, first };
    VkPipelineStageFlags observed_stages[] = { transfer_stage, transfer_stage };
    VkTimelineSemaphoreSubmitInfo observed_info{};
    observed_info.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    observed_info.waitSemaphoreValueCount = observed_info.signalSemaphoreValueCount = 2;
    observed_info.pWaitSemaphoreValues = wait_guarded;
    observed_info.pSignalSemaphoreValues = signal_guarded;
    VkSubmitInfo observed_submit{};
    observed_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    observed_submit.pNext = &observed_info;
    observed_submit.waitSemaphoreCount = observed_submit.signalSemaphoreCount = 2;
    observed_submit.pWaitSemaphores = observed_submit.pSignalSemaphores = observed_semaphores;
    observed_submit.pWaitDstStageMask = observed_stages;
    observed_wait_source = wait_guarded;
    observed_signal_source = signal_guarded;
    osvgpu_vulkan_fixture_timeline_observer(observe_timeline_snapshot);
    assert(queue_submit(queue, 1, &observed_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    osvgpu_vulkan_fixture_timeline_observer(nullptr);
    assert(observed_snapshots == 1 && osvgpu_vulkan_fixture_timeline_live_arrays() == 2);
    signal_info.semaphore = first;
    signal_info.value = 41;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    assert(get_counter(device, first, &value) == VK_SUCCESS && value == 73);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() == 0);
    assert(VirtualFree(wait_pages, 0, MEM_RELEASE));
    assert(VirtualFree(signal_pages, 0, MEM_RELEASE));

    uint64_t unresolved_value = UINT64_MAX;
    VkTimelineSemaphoreSubmitInfo rollback_values{};
    rollback_values.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    rollback_values.waitSemaphoreValueCount = 1;
    rollback_values.pWaitSemaphoreValues = &unresolved_value;
    rollback_values.signalSemaphoreValueCount = 1;
    rollback_values.pSignalSemaphoreValues = &unresolved_value;
    submit.pNext = &rollback_values;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &first;
    submit.pWaitDstStageMask = &transfer_stage;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &first;
    osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(1);
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() == 0);
    osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(-1);
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() == 0);

    VkTimelineSemaphoreSubmitInfo future_wait{};
    future_wait.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    VkSemaphore mixed_waits[] = { binary, first };
    VkPipelineStageFlags mixed_stages[] = { transfer_stage, transfer_stage };
    const uint64_t future_wait_value = 500;
    uint64_t mixed_wait_values[] = { UINT64_MAX, future_wait_value };
    future_wait.waitSemaphoreValueCount = 2;
    future_wait.pWaitSemaphoreValues = mixed_wait_values;
    submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.pNext = &future_wait;
    submit.waitSemaphoreCount = 2;
    submit.pWaitSemaphores = mixed_waits;
    submit.pWaitDstStageMask = mixed_stages;
    const ULONGLONG submit_start = GetTickCount64();
    osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(0);
    future_wait.waitSemaphoreValueCount = 1;
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    future_wait.waitSemaphoreValueCount = 2;
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(-1);
    assert(queue_submit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS &&
        GetTickCount64() - submit_start < 1000);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() > 0);
    signal_info.semaphore = first;
    signal_info.value = future_wait_value;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    assert(get_counter(device, first, &value) == VK_SUCCESS && value == future_wait_value &&
        osvgpu_vulkan_fixture_timeline_live_arrays() == 0);
    destroy_semaphore(device, binary, nullptr);

    const auto create_fence = reinterpret_cast<PFN_vkCreateFence>(gdpa(device, "vkCreateFence"));
    const auto fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(gdpa(device, "vkGetFenceStatus"));
    const auto destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(gdpa(device, "vkDestroyFence"));
    assert(create_fence && fence_status && destroy_fence);
    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence deferred_fence{}, following_fence{};
    assert(create_fence(device, &fence_info, nullptr, &deferred_fence) == VK_SUCCESS);
    assert(create_fence(device, &fence_info, nullptr, &following_fence) == VK_SUCCESS);
    uint64_t wait_for_host = 1000;
    uint64_t signal_from_queue = 1001;
    VkTimelineSemaphoreSubmitInfo deferred_info{};
    deferred_info.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    deferred_info.waitSemaphoreValueCount = 1;
    deferred_info.pWaitSemaphoreValues = &wait_for_host;
    deferred_info.signalSemaphoreValueCount = 1;
    deferred_info.pSignalSemaphoreValues = &signal_from_queue;
    submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.pNext = &deferred_info;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &first;
    submit.pWaitDstStageMask = &transfer_stage;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &second;
    uint64_t premature_value = 999;
    VkTimelineSemaphoreSubmitInfo premature_info{};
    premature_info.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    premature_info.signalSemaphoreValueCount = 1;
    premature_info.pSignalSemaphoreValues = &premature_value;
    VkSubmitInfo premature_submit{};
    premature_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    premature_submit.pNext = &premature_info;
    premature_submit.signalSemaphoreCount = 1;
    premature_submit.pSignalSemaphores = &first;
    const VkSubmitInfo rejected_batches[] = {submit, premature_submit};
    assert(queue_submit(queue, 2, rejected_batches, deferred_fence) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(fence_status(device, deferred_fence) == VK_NOT_READY);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() == 0);
    assert(queue_submit(queue, 1, &submit, deferred_fence) == VK_SUCCESS);
    assert(fence_status(device, deferred_fence) == VK_NOT_READY);

    const auto pending_arrays = osvgpu_vulkan_fixture_timeline_live_arrays();
    assert(queue_submit(queue, 1, &premature_submit, following_fence) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(fence_status(device, following_fence) == VK_NOT_READY);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() == pending_arrays);
    wait_for_host = UINT64_MAX;
    signal_from_queue = 1002;
    deferred_info.waitSemaphoreValueCount = 0;
    submit.waitSemaphoreCount = 0;
    assert(queue_submit(queue, 1, &submit, following_fence) == VK_SUCCESS);
    assert(fence_status(device, following_fence) == VK_NOT_READY);
    signal_from_queue = UINT64_MAX;
    signal_info.semaphore = first;
    signal_info.value = 1000;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    assert(fence_status(device, deferred_fence) == VK_SUCCESS);
    assert(fence_status(device, following_fence) == VK_SUCCESS);
    assert(get_counter(device, second, &value) == VK_SUCCESS && value == 1002);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() == 0);
    destroy_fence(device, following_fence, nullptr);
    destroy_fence(device, deferred_fence, nullptr);
    std::puts("PASS fixture timeline FIFO: same-thread signal, owned values and fence retirement");

    // Mixed binary/timeline submits use the same FIFO. A preceding binary
    // signal is projected for validation, then consumed when the later batch
    // becomes ready after a same-thread host timeline signal.
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 0;
    semaphore_info.pNext = &type;
    VkSemaphore mixed_gate{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &mixed_gate) == VK_SUCCESS);
    type.semaphoreType = VK_SEMAPHORE_TYPE_BINARY;
    semaphore_info.pNext = nullptr;
    VkSemaphore fifo_binary{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &fifo_binary) == VK_SUCCESS);
    VkFence mixed_fence{};
    assert(create_fence(device, &fence_info, nullptr, &mixed_fence) == VK_SUCCESS);
    for (uint32_t i = 0; i < 64; ++i) deferred_destination[i] = 0xa5;
    VkSubmitInfo mixed_batches[2]{};
    mixed_batches[0].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    mixed_batches[0].signalSemaphoreCount = 1;
    mixed_batches[0].pSignalSemaphores = &fifo_binary;
    VkSemaphore mixed_fifo_waits[] = { fifo_binary, mixed_gate };
    VkPipelineStageFlags mixed_fifo_stages[] = { transfer_stage, transfer_stage };
    uint64_t mixed_fifo_values[] = { UINT64_MAX, 1 };
    VkTimelineSemaphoreSubmitInfo mixed_fifo_info{};
    mixed_fifo_info.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    mixed_fifo_info.waitSemaphoreValueCount = 2;
    mixed_fifo_info.pWaitSemaphoreValues = mixed_fifo_values;
    mixed_batches[1].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    mixed_batches[1].pNext = &mixed_fifo_info;
    mixed_batches[1].waitSemaphoreCount = 2;
    mixed_batches[1].pWaitSemaphores = mixed_fifo_waits;
    mixed_batches[1].pWaitDstStageMask = mixed_fifo_stages;
    mixed_batches[1].commandBufferCount = 1;
    mixed_batches[1].pCommandBuffers = &deferred_command;
    assert(queue_submit(queue, 2, mixed_batches, mixed_fence) == VK_SUCCESS);
    assert(fence_status(device, mixed_fence) == VK_NOT_READY);
    for (uint32_t i = 0; i < 64; ++i) assert(deferred_destination[i] == 0xa5);
    const auto mixed_pending_arrays = osvgpu_vulkan_fixture_timeline_live_arrays();
    assert(mixed_pending_arrays > 0);
    assert(queue_submit(queue, 1, &mixed_batches[1], VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(fence_status(device, mixed_fence) == VK_NOT_READY &&
        osvgpu_vulkan_fixture_timeline_live_arrays() == mixed_pending_arrays);
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    signal_info.semaphore = mixed_gate;
    signal_info.value = 1;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    simulate_ranged_copy = false;
    assert(fence_status(device, mixed_fence) == VK_SUCCESS);
    assert(std::memcmp(deferred_destination, deferred_source, 64) == 0);
    VkSubmitInfo consumed_binary_wait{};
    consumed_binary_wait.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    consumed_binary_wait.waitSemaphoreCount = 1;
    consumed_binary_wait.pWaitSemaphores = &fifo_binary;
    consumed_binary_wait.pWaitDstStageMask = &transfer_stage;
    assert(queue_submit(queue, 1, &consumed_binary_wait, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(osvgpu_vulkan_fixture_timeline_live_arrays() == 0);
    destroy_fence(device, mixed_fence, nullptr);
    destroy_semaphore(device, fifo_binary, nullptr);
    destroy_semaphore(device, mixed_gate, nullptr);
    std::puts("PASS fixture mixed binary/timeline FIFO: projected reservations, execution consumption, rollback and fence retirement");

    // Binary-only and semaphore-free followers must remain behind an
    // unresolved timeline head. The binary wait is valid only because the
    // predecessor projects its signal into the FIFO; an unavailable wait
    // rolls back without disturbing either queued fence.
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 0;
    semaphore_info.pNext = &type;
    VkSemaphore follower_gate{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &follower_gate) == VK_SUCCESS);
    type.semaphoreType = VK_SEMAPHORE_TYPE_BINARY;
    semaphore_info.pNext = nullptr;
    VkSemaphore projected_signal{}, unavailable_wait{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &projected_signal) == VK_SUCCESS);
    assert(create_semaphore(device, &semaphore_info, nullptr, &unavailable_wait) == VK_SUCCESS);
    VkFence head_fence{}, binary_follower_fence{}, empty_follower_fence{}, zero_follower_fence{}, rejected_fence{};
    assert(create_fence(device, &fence_info, nullptr, &head_fence) == VK_SUCCESS);
    assert(create_fence(device, &fence_info, nullptr, &binary_follower_fence) == VK_SUCCESS);
    assert(create_fence(device, &fence_info, nullptr, &empty_follower_fence) == VK_SUCCESS);
    assert(create_fence(device, &fence_info, nullptr, &zero_follower_fence) == VK_SUCCESS);
    assert(create_fence(device, &fence_info, nullptr, &rejected_fence) == VK_SUCCESS);
    const uint64_t follower_wait_value = 1;
    VkTimelineSemaphoreSubmitInfo follower_timeline{};
    follower_timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    follower_timeline.waitSemaphoreValueCount = 1;
    follower_timeline.pWaitSemaphoreValues = &follower_wait_value;
    VkSubmitInfo unresolved_head{};
    unresolved_head.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    unresolved_head.pNext = &follower_timeline;
    unresolved_head.waitSemaphoreCount = 1;
    unresolved_head.pWaitSemaphores = &follower_gate;
    unresolved_head.pWaitDstStageMask = &transfer_stage;
    unresolved_head.signalSemaphoreCount = 1;
    unresolved_head.pSignalSemaphores = &projected_signal;
    assert(queue_submit(queue, 1, &unresolved_head, head_fence) == VK_SUCCESS);
    assert(fence_status(device, head_fence) == VK_NOT_READY);
    VkFence zero_sync2_fence{};
    assert(create_fence(device, &fence_info, nullptr, &zero_sync2_fence) == VK_SUCCESS);
    assert(queue_submit2(queue, 0, nullptr, zero_sync2_fence) == VK_SUCCESS);
    assert(queue_submit2(queue, 0, nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(fence_status(device, zero_sync2_fence) == VK_NOT_READY);
    for (uint32_t i = 0; i < 64; ++i) deferred_destination[i] = 0xa5;
    VkSubmitInfo binary_follower{};
    binary_follower.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    binary_follower.waitSemaphoreCount = 1;
    binary_follower.pWaitSemaphores = &projected_signal;
    binary_follower.pWaitDstStageMask = &transfer_stage;
    binary_follower.commandBufferCount = 1;
    binary_follower.pCommandBuffers = &deferred_command;
    assert(queue_submit(queue, 1, &binary_follower, binary_follower_fence) == VK_SUCCESS);
    VkSubmitInfo invalid_follower = binary_follower;
    invalid_follower.pWaitSemaphores = &unavailable_wait;
    assert(queue_submit(queue, 1, &invalid_follower, rejected_fence) ==
        VK_ERROR_INITIALIZATION_FAILED);
    VkSubmitInfo semaphore_free_follower{};
    semaphore_free_follower.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    assert(queue_submit(queue, 1, &semaphore_free_follower,
        empty_follower_fence) == VK_SUCCESS);
    assert(queue_submit(queue, 0, nullptr, zero_follower_fence) == VK_SUCCESS);
    assert(queue_submit(queue, 0, nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(queue_submit(queue, 0, nullptr, zero_follower_fence) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(fence_status(device, zero_follower_fence) == VK_NOT_READY);
    assert(fence_status(device, head_fence) == VK_NOT_READY);
    assert(fence_status(device, binary_follower_fence) == VK_NOT_READY);
    assert(fence_status(device, empty_follower_fence) == VK_NOT_READY);
    assert(fence_status(device, rejected_fence) == VK_NOT_READY);
    for (uint32_t i = 0; i < 64; ++i) assert(deferred_destination[i] == 0xa5);
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    signal_info.semaphore = follower_gate;
    signal_info.value = follower_wait_value;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    simulate_ranged_copy = false;
    assert(fence_status(device, head_fence) == VK_SUCCESS);
    assert(fence_status(device, binary_follower_fence) == VK_SUCCESS);
    assert(fence_status(device, empty_follower_fence) == VK_SUCCESS);
    assert(fence_status(device, zero_follower_fence) == VK_SUCCESS);
    assert(fence_status(device, zero_sync2_fence) == VK_SUCCESS);
    assert(fence_status(device, rejected_fence) == VK_NOT_READY);
    assert(std::memcmp(deferred_destination, deferred_source, 64) == 0);
    assert(queue_submit(queue, 1, &invalid_follower, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    destroy_fence(device, zero_follower_fence, nullptr);
    destroy_fence(device, rejected_fence, nullptr);
    destroy_fence(device, empty_follower_fence, nullptr);
    destroy_fence(device, zero_sync2_fence, nullptr);
    destroy_fence(device, binary_follower_fence, nullptr);
    destroy_fence(device, head_fence, nullptr);
    destroy_semaphore(device, unavailable_wait, nullptr);
    destroy_semaphore(device, projected_signal, nullptr);
    destroy_semaphore(device, follower_gate, nullptr);
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    std::puts("PASS fixture timeline FIFO binary and semaphore-free followers: projected wait, ordered fences, exact copy and rollback");

    // A deferred blit must retain both image objects and their bound storage
    // until the timeline wait resolves or device teardown retires the queue.
    const void *saved_blit_backing_pages[2] = {backing_pages[0], backing_pages[1]};
    const auto create_blit_image = reinterpret_cast<PFN_vkCreateImage>(
        gdpa(device, "vkCreateImage"));
    const auto destroy_blit_image = reinterpret_cast<PFN_vkDestroyImage>(
        gdpa(device, "vkDestroyImage"));
    const auto blit_image_requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
        gdpa(device, "vkGetImageMemoryRequirements"));
    const auto blit_allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(
        gdpa(device, "vkAllocateMemory"));
    const auto blit_free_memory = reinterpret_cast<PFN_vkFreeMemory>(
        gdpa(device, "vkFreeMemory"));
    const auto blit_map_memory = reinterpret_cast<PFN_vkMapMemory>(
        gdpa(device, "vkMapMemory"));
    const auto blit_unmap_memory = reinterpret_cast<PFN_vkUnmapMemory>(
        gdpa(device, "vkUnmapMemory"));
    const auto blit_bind_image = reinterpret_cast<PFN_vkBindImageMemory>(
        gdpa(device, "vkBindImageMemory"));
    // This mock device is transfer-only, so the fixture records without the
    // queue requirement.
    const PFN_vkCmdBlitImage record_blit = osvgpu_vulkan_fixture_cmd_blit_image;
    const auto record_blit_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(
        gdpa(device, "vkCmdPipelineBarrier"));
    assert(create_blit_image && destroy_blit_image && blit_image_requirements &&
        blit_allocate_memory && blit_free_memory && blit_map_memory &&
        blit_unmap_memory && blit_bind_image && record_blit && record_blit_barrier);
    VkImageCreateInfo blit_image_info{};
    blit_image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    blit_image_info.imageType = VK_IMAGE_TYPE_2D;
    blit_image_info.format = VK_FORMAT_R8_UNORM;
    blit_image_info.extent = {1, 1, 1};
    blit_image_info.mipLevels = blit_image_info.arrayLayers = 1;
    blit_image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    blit_image_info.tiling = VK_IMAGE_TILING_LINEAR;
    blit_image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
    blit_image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    blit_image_info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    VkImage retained_images[2]{};
    VkDeviceMemory retained_image_memory[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        assert(create_blit_image(device, &blit_image_info, nullptr,
            &retained_images[i]) == VK_SUCCESS);
        VkMemoryRequirements req{};
        blit_image_requirements(device, retained_images[i], &req);
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = req.size;
        allocation.memoryTypeIndex = 0;
        assert(blit_allocate_memory(device, &allocation, nullptr,
            &retained_image_memory[i]) == VK_SUCCESS);
        assert(blit_bind_image(device, retained_images[i], retained_image_memory[i],
            0) == VK_SUCCESS);
    }
    void *blit_map[2]{};
    assert(blit_map_memory(device, retained_image_memory[0], 0, 1, 0,
        &blit_map[0]) == VK_SUCCESS);
    assert(blit_map_memory(device, retained_image_memory[1], 0, 1, 0,
        &blit_map[1]) == VK_SUCCESS);
    *static_cast<unsigned char *>(blit_map[0]) = 0x6d;
    *static_cast<unsigned char *>(blit_map[1]) = 0xa5;
    blit_unmap_memory(device, retained_image_memory[0]);
    blit_unmap_memory(device, retained_image_memory[1]);
    VkImageBlit retained_region{};
    retained_region.srcSubresource = retained_region.dstSubresource =
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    retained_region.srcOffsets[1] = {1, 1, 1};
    retained_region.dstOffsets[1] = {1, 1, 1};
    VkCommandBuffer retained_blit_command{};
    assert(allocate_commands(device, &deferred_allocate, &retained_blit_command) == VK_SUCCESS);
    assert(begin_command(retained_blit_command, &deferred_begin) == VK_SUCCESS);
    VkImageMemoryBarrier retained_barriers[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        retained_barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        retained_barriers[i].oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
        retained_barriers[i].newLayout = i ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL :
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        retained_barriers[i].srcQueueFamilyIndex = retained_barriers[i].dstQueueFamilyIndex =
            VK_QUEUE_FAMILY_IGNORED;
        retained_barriers[i].image = retained_images[i];
        retained_barriers[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    record_blit_barrier(retained_blit_command, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2,
        retained_barriers);
    record_blit(retained_blit_command, retained_images[0],
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, retained_images[1],
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &retained_region, VK_FILTER_NEAREST);
    assert(end_command(retained_blit_command) == VK_SUCCESS);
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 0;
    semaphore_info.pNext = &type;
    VkSemaphore blit_wait{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &blit_wait) == VK_SUCCESS);
    type.semaphoreType = VK_SEMAPHORE_TYPE_BINARY;
    semaphore_info.pNext = nullptr;
    VkTimelineSemaphoreSubmitInfo blit_timeline{};
    blit_timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    blit_timeline.waitSemaphoreValueCount = 1;
    blit_timeline.pWaitSemaphoreValues = &cleanup_wait_one;
    VkSubmitInfo blit_submit{};
    blit_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    blit_submit.pNext = &blit_timeline;
    blit_submit.waitSemaphoreCount = 1;
    blit_submit.pWaitSemaphores = &blit_wait;
    blit_submit.pWaitDstStageMask = &deferred_stage;
    blit_submit.commandBufferCount = 1;
    blit_submit.pCommandBuffers = &retained_blit_command;
    VkFence blit_fence{};
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr,
        &blit_fence) == VK_SUCCESS);
    expect_blit_staging = true;
    const VkResult blit_submit_result = queue_submit(queue, 1, &blit_submit, blit_fence);
    if (blit_submit_result != VK_SUCCESS)
        std::printf("deferred blit submit result=%d\n", static_cast<int>(blit_submit_result));
    assert(blit_submit_result == VK_SUCCESS &&
        deferred_fence_status(device, blit_fence) == VK_NOT_READY);
    VkHostImageLayoutTransitionInfo concurrent_host_transition{};
    concurrent_host_transition.sType = VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO;
    concurrent_host_transition.image = retained_images[0];
    concurrent_host_transition.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    concurrent_host_transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    concurrent_host_transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    assert(osvgpu_vulkan_fixture_transition_image_layout(device, 1,
        &concurrent_host_transition) == VK_ERROR_INITIALIZATION_FAILED);
    destroy_blit_image(device, retained_images[0], nullptr);
    destroy_blit_image(device, retained_images[1], nullptr);
    assert(osvgpu_vulkan_fixture_resource_live(device, VK_NULL_HANDLE,
        retained_images[0], VK_NULL_HANDLE) &&
        osvgpu_vulkan_fixture_resource_live(device, VK_NULL_HANDLE,
        retained_images[1], VK_NULL_HANDLE));
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    osvgpu_wddm_buffer_copy *const buffers[3] = {&command, &command_next, &command_final};
    D3DDDI_ALLOCATIONLIST *const lists[3] = {refs, refs_next, refs_final};
    osvgpu_wddm_buffer_copy saved_buffers[3];
    D3DDDI_ALLOCATIONLIST saved_lists[3][2];
    for (int i = 0; i < 3; ++i) {
        saved_buffers[i] = *buffers[i];
        std::memcpy(saved_lists[i], lists[i], sizeof(saved_lists[i]));
        *buffers[i] = {};
        std::memset(lists[i], 0, sizeof(saved_lists[i]));
    }
    signal_info.semaphore = blit_wait;
    signal_info.value = 1;
    assert(signal(device, &signal_info) == VK_SUCCESS &&
        deferred_fence_status(device, blit_fence) == VK_SUCCESS);
    simulate_ranged_copy = false;
    assert(!osvgpu_vulkan_fixture_resource_live(device, VK_NULL_HANDLE,
        retained_images[0], VK_NULL_HANDLE) &&
        !osvgpu_vulkan_fixture_resource_live(device, VK_NULL_HANDLE,
        retained_images[1], VK_NULL_HANDLE));
    assert(blit_map_memory(device, retained_image_memory[1], 0, 1, 0,
        &blit_map[1]) == VK_SUCCESS && *static_cast<unsigned char *>(blit_map[1]) == 0x6d);
    blit_unmap_memory(device, retained_image_memory[1]);
    assert(blit_staging_creates == 1 && blit_staging_renders == 1 && blit_staging_destroys == 1);
    expect_blit_staging = false;
    // Later cases read what earlier packets left behind: put back every buffer
    // the blit did not write.
    for (int i = 0; i < 3; ++i) {
        if (!buffers[i]->magic) *buffers[i] = saved_buffers[i];
        if (!lists[i][0].hAllocation)
            std::memcpy(lists[i], saved_lists[i], sizeof(saved_lists[i]));
    }
    blit_free_memory(device, retained_image_memory[0], nullptr);
    blit_free_memory(device, retained_image_memory[1], nullptr);
    destroy_deferred_fence(device, blit_fence, nullptr);
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    backing_pages[0] = saved_blit_backing_pages[0];
    backing_pages[1] = saved_blit_backing_pages[1];
    std::puts("PASS deferred image blit retention: images pinned until wait, exact blit readback and fence retirement");

    VkImage barrier_only_image{};
    assert(create_blit_image(device, &blit_image_info, nullptr,
        &barrier_only_image) == VK_SUCCESS);
    VkMemoryRequirements barrier_memory_requirements{};
    blit_image_requirements(device, barrier_only_image, &barrier_memory_requirements);
    VkMemoryAllocateInfo barrier_allocation{};
    barrier_allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    barrier_allocation.allocationSize = barrier_memory_requirements.size;
    VkDeviceMemory barrier_memory{};
    assert(blit_allocate_memory(device, &barrier_allocation, nullptr, &barrier_memory) == VK_SUCCESS);
    assert(blit_bind_image(device, barrier_only_image, barrier_memory, 0) == VK_SUCCESS);
    VkCommandBuffer barrier_command{};
    assert(allocate_commands(device, &deferred_allocate, &barrier_command) == VK_SUCCESS);
    assert(begin_command(barrier_command, &deferred_begin) == VK_SUCCESS);
    VkImageMemoryBarrier2 barrier_only{};
    barrier_only.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier_only.oldLayout = barrier_only.newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier_only.srcQueueFamilyIndex = barrier_only.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier_only.image = barrier_only_image;
    barrier_only.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo barrier_dependency{};
    barrier_dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    barrier_dependency.imageMemoryBarrierCount = 1;
    barrier_dependency.pImageMemoryBarriers = &barrier_only;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2(barrier_command, &barrier_dependency);
    assert(end_command(barrier_command) == VK_SUCCESS);
    const uint64_t barrier_wait_value = 2;
    blit_timeline.pWaitSemaphoreValues = &barrier_wait_value;
    blit_submit.pCommandBuffers = &barrier_command;
    VkFence barrier_fence{};
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr, &barrier_fence) == VK_SUCCESS);
    const auto barrier_render_round = render_round;
    assert(queue_submit(queue, 1, &blit_submit, barrier_fence) == VK_SUCCESS);
    assert(deferred_fence_status(device, barrier_fence) == VK_NOT_READY);
    destroy_blit_image(device, barrier_only_image, nullptr);
    assert(osvgpu_vulkan_fixture_resource_live(device, VK_NULL_HANDLE,
        barrier_only_image, VK_NULL_HANDLE));
    signal_info.semaphore = blit_wait;
    signal_info.value = barrier_wait_value;
    assert(signal(device, &signal_info) == VK_SUCCESS);
    assert(deferred_fence_status(device, barrier_fence) == VK_SUCCESS &&
        render_round == barrier_render_round);
    assert(!osvgpu_vulkan_fixture_resource_live(device, VK_NULL_HANDLE,
        barrier_only_image, VK_NULL_HANDLE));
    blit_free_memory(device, barrier_memory, nullptr);
    destroy_deferred_fence(device, barrier_fence, nullptr);
    backing_pages[0] = saved_blit_backing_pages[0];
    backing_pages[1] = saved_blit_backing_pages[1];
    std::puts("PASS deferred Pipeline Barrier 2 image lifetime: barrier-only pin and fence retirement");

    VkDevice other{};
    assert(create_device(physical, &info, nullptr, &other) == VK_SUCCESS && other);
    const auto other_counter = reinterpret_cast<PFN_vkGetSemaphoreCounterValueKHR>(
        gdpa(other, "vkGetSemaphoreCounterValueKHR"));
    const auto other_signal = reinterpret_cast<PFN_vkSignalSemaphoreKHR>(
        gdpa(other, "vkSignalSemaphoreKHR"));
    const auto other_wait = reinterpret_cast<PFN_vkWaitSemaphoresKHR>(
        gdpa(other, "vkWaitSemaphoresKHR"));
    assert(other_counter && other_signal && other_wait);
    assert(other_counter(other, first, &value) == VK_ERROR_INITIALIZATION_FAILED);
    signal_info.semaphore = first;
    signal_info.value = 10;
    assert(other_signal(other, &signal_info) == VK_ERROR_INITIALIZATION_FAILED);
    wait_info.semaphoreCount = 1;
    wait_info.pSemaphores = &first;
    wait_info.pValues = values;
    assert(other_wait(other, &wait_info, 0) == VK_ERROR_INITIALIZATION_FAILED);
    destroy_device(other, nullptr);
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 0;
    semaphore_info.pNext = &type;
    VkSemaphore lost_wait{}, lost_done{};
    assert(create_semaphore(device, &semaphore_info, nullptr, &lost_wait) == VK_SUCCESS);
    assert(create_semaphore(device, &semaphore_info, nullptr, &lost_done) == VK_SUCCESS);
    VkFence lost_command_fence{};
    assert(create_deferred_fence(device, &deferred_fence_info, nullptr,
        &lost_command_fence) == VK_SUCCESS);
    const uint64_t lost_wait_value = 1, lost_signal_value = 1;
    deferred_command_timeline.waitSemaphoreValueCount = 1;
    deferred_command_timeline.pWaitSemaphoreValues = &lost_wait_value;
    deferred_command_timeline.signalSemaphoreValueCount = 1;
    deferred_command_timeline.pSignalSemaphoreValues = &lost_signal_value;
    deferred_command_submit.pWaitSemaphores = &lost_wait;
    deferred_command_submit.pSignalSemaphores = &lost_done;
    assert(queue_submit(queue, 1, &deferred_command_submit,
        lost_command_fence) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_pending_occurrences(deferred_command) == 1 &&
        osvgpu_vulkan_fixture_fence_in_flight(lost_command_fence));
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = 64;
    simulate_ranged_copy = true;
    fail = 'R';
    signal_info.semaphore = lost_wait;
    signal_info.value = 1;
    assert(signal(device, &signal_info) == VK_ERROR_DEVICE_LOST);
    fail = 0;
    simulate_ranged_copy = false;
    assert(osvgpu_vulkan_fixture_pending_occurrences(deferred_command) == 0 &&
        !osvgpu_vulkan_fixture_fence_in_flight(lost_command_fence));
    assert(deferred_fence_status(device, lost_command_fence) == VK_ERROR_DEVICE_LOST);
    render_round = 0;
    active_command = &command;
    active_refs = refs;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    destroy_fence(device, lost_command_fence, nullptr);
    destroy_semaphore(device, lost_wait, nullptr);
    destroy_semaphore(device, lost_done, nullptr);
    std::puts("PASS deferred timeline command device loss: pending command and fence cleanup");
    destroy_semaphore(device, first, nullptr);
    destroy_semaphore(device, second, nullptr);
    destroy_device(device, nullptr);
    std::puts("PASS fixture-only timeline submit preflight: conditional mixed-side counts, ignored binary values, owned snapshot rollback, deferred wait rejection");
}

struct event_wait_submit_args {
    VkQueue queue;
    PFN_vkQueueSubmit submit;
    VkSubmitInfo info;
    VkResult result;
};

static DWORD WINAPI event_wait_submit_thread(void *context)
{
    auto *args = static_cast<event_wait_submit_args *>(context);
    args->result = args->submit(args->queue, 1, &args->info, VK_NULL_HANDLE);
    return 0;
}

struct layout_registry_thread_args {
    VkDevice device;
    VkDescriptorSetLayout stable_layout;
    PFN_vkCreateDescriptorSetLayout create_set_layout;
    PFN_vkDestroyDescriptorSetLayout destroy_set_layout;
    PFN_vkCreatePipelineLayout create_pipeline_layout;
    PFN_vkDestroyPipelineLayout destroy_pipeline_layout;
    HANDLE start;
    LONG failures;
    bool pipeline;
};

static DWORD WINAPI layout_registry_thread(void *context)
{
    auto *args = static_cast<layout_registry_thread_args *>(context);
    if (WaitForSingleObject(args->start, 30000) != WAIT_OBJECT_0) {
        InterlockedIncrement(&args->failures);
        return 0;
    }
    for (unsigned i = 0; i < 1000; ++i) {
        if (args->pipeline) {
            VkPipelineLayoutCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            info.setLayoutCount = 1;
            info.pSetLayouts = &args->stable_layout;
            VkPipelineLayout layout{};
            if (args->create_pipeline_layout(args->device, &info, nullptr, &layout) !=
                    VK_SUCCESS || !layout) {
                InterlockedIncrement(&args->failures);
                continue;
            }
            args->destroy_pipeline_layout(args->device, layout, nullptr);
        } else {
            VkDescriptorSetLayoutBinding binding{};
            binding.binding = 0;
            binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            binding.descriptorCount = 1;
            binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            VkDescriptorSetLayoutCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            info.bindingCount = 1;
            info.pBindings = &binding;
            VkDescriptorSetLayout layout{};
            if (args->create_set_layout(args->device, &info, nullptr, &layout) !=
                    VK_SUCCESS || !layout) {
                InterlockedIncrement(&args->failures);
                continue;
            }
            args->destroy_set_layout(args->device, layout, nullptr);
        }
    }
    return 0;
}

static api_resource *find_api_resource(D3DKMT_HANDLE handle)
{
    for (UINT i = 0; i < api_resource_count; ++i)
        if (api_resources[i].handle == handle && api_resources[i].live)
            return &api_resources[i];
    return nullptr;
}

static void test_empty_submissions(PFN_vkGetDeviceProcAddr gdpa,
    PFN_vkCreateDevice create_device_api, PFN_vkDestroyDevice destroy_device_api,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &info)
{
    trace.clear();VkDevice device{};
    assert(create_device_api(physical,&info,nullptr,&device)==VK_SUCCESS);
    const auto get_queue=reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(device,"vkGetDeviceQueue"));
    const auto submit=reinterpret_cast<PFN_vkQueueSubmit>(gdpa(device,"vkQueueSubmit"));
    const auto create_pool=reinterpret_cast<PFN_vkCreateCommandPool>(gdpa(device,"vkCreateCommandPool"));
    const auto destroy_pool=reinterpret_cast<PFN_vkDestroyCommandPool>(gdpa(device,"vkDestroyCommandPool"));
    const auto allocate=reinterpret_cast<PFN_vkAllocateCommandBuffers>(gdpa(device,"vkAllocateCommandBuffers"));
    const auto begin=reinterpret_cast<PFN_vkBeginCommandBuffer>(gdpa(device,"vkBeginCommandBuffer"));
    const auto end=reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(device,"vkEndCommandBuffer"));
    const auto wait=reinterpret_cast<PFN_vkQueueWaitIdle>(gdpa(device,"vkQueueWaitIdle"));
    assert(get_queue&&submit&&create_pool&&destroy_pool&&allocate&&begin&&end&&wait);
    VkQueue queue{};get_queue(device,0,0,&queue);assert(queue);
    const auto before=trace;assert(before=="AQDC"); // no allocation attached
    assert(submit(queue,0,nullptr,VK_NULL_HANDLE)==VK_SUCCESS&&trace==before);
    VkSubmitInfo batches[3]{};for(auto &batch:batches)batch.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
    assert(submit(queue,3,batches,VK_NULL_HANDLE)==VK_SUCCESS&&trace==before);
    VkCommandPoolCreateInfo pi{};pi.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool{};assert(create_pool(device,&pi,nullptr,&pool)==VK_SUCCESS);
    VkCommandBufferAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool=pool;ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ai.commandBufferCount=1;
    VkCommandBuffer command{};assert(allocate(device,&ai,&command)==VK_SUCCESS);
    VkCommandBufferBeginInfo bi{};bi.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    assert(begin(command,&bi)==VK_SUCCESS&&end(command)==VK_SUCCESS);
    batches[1].commandBufferCount=1;batches[1].pCommandBuffers=&command;
    assert(submit(queue,3,batches,VK_NULL_HANDLE)==VK_SUCCESS&&trace==before);
    assert(submit(queue,1,&batches[1],VK_NULL_HANDLE)==VK_SUCCESS&&wait(queue)==VK_SUCCESS&&trace==before);
    destroy_pool(device,pool,nullptr);destroy_device_api(device,nullptr);
    std::puts("PASS zero-submit, empty batches and empty executable buffers without backend allocations or work");
}

static VKAPI_ATTR void *VKAPI_CALL device_allocate(void *context, size_t bytes,
    size_t alignment, VkSystemAllocationScope scope)
{
    assert((scope == VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_DEVICE ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_OBJECT ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_COMMAND ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_CACHE) && alignment <= alignof(void *));
    auto &state = *static_cast<device_allocator_state *>(context);
    if (state.lock_probe_device &&
        !osvgpu_vulkan_fixture_device_lock_available(state.lock_probe_device))
        ++state.callbacks_under_device_lock;
    ++state.allocated;
    if (scope == VK_SYSTEM_ALLOCATION_SCOPE_CACHE) ++state.cache_scope_allocated;
    if (fail_device_allocation) return nullptr;
    if (device_allocation_fail_countdown == 0) {
        device_allocation_fail_countdown = -1;
        return nullptr;
    }
    if (device_allocation_fail_countdown > 0) --device_allocation_fail_countdown;
    if (!state.first_allocation_size) state.first_allocation_size = bytes;
    if (state.reuse_enabled && bytes == state.reuse_size && state.reuse_address) {
        void *result = state.reuse_address;
        state.reuse_address = nullptr;
        return result;
    }
    return std::malloc(bytes);
}
static VKAPI_ATTR void *VKAPI_CALL device_reallocate(void *context, void *original,
    size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{
    assert((scope == VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_DEVICE ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_OBJECT ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_COMMAND ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_CACHE) && alignment <= alignof(void *));
    if (context) {
        auto &state = *static_cast<device_allocator_state *>(context);
        if (state.lock_probe_device &&
            !osvgpu_vulkan_fixture_device_lock_available(state.lock_probe_device))
            ++state.callbacks_under_device_lock;
    }
    return std::realloc(original, bytes);
}
static VKAPI_ATTR void VKAPI_CALL device_free(void *context, void *memory)
{
    auto &state = *static_cast<device_allocator_state *>(context);
    if (state.lock_probe_device &&
        !osvgpu_vulkan_fixture_device_lock_available(state.lock_probe_device))
        ++state.callbacks_under_device_lock;
    ++state.freed;
    if (state.reuse_enabled && memory == state.reuse_target && !state.reuse_address) {
        state.reuse_address = memory;
        return;
    }
    std::free(memory);
}
static VKAPI_ATTR void *VKAPI_CALL compatible_device_allocate(void *context,
    size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{
    return device_allocate(context, bytes, alignment, scope);
}
static VKAPI_ATTR void *VKAPI_CALL compatible_device_reallocate(void *context,
    void *original, size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{
    return device_reallocate(context, original, bytes, alignment, scope);
}
static VKAPI_ATTR void VKAPI_CALL compatible_device_free(void *context, void *memory)
{
    device_free(context, memory);
}

struct aligned_allocator_state {
    size_t allocation_calls, allocated, freed, reallocated;
    size_t scope_allocations[5];
    bool fail_next_allocation, fail_next_reallocation;
};
struct aligned_allocation_header {
    void *base;
    size_t size;
    size_t alignment;
    uint64_t magic;
};
static constexpr uint64_t aligned_allocation_magic = UINT64_C(0x41a19edc0ffee123);

static VKAPI_ATTR void *VKAPI_CALL aligned_allocate(void *context, size_t bytes,
    size_t alignment, VkSystemAllocationScope scope)
{
    assert(alignment && !(alignment & (alignment - 1)) &&
        static_cast<unsigned>(scope) < 5);
    auto &state = *static_cast<aligned_allocator_state *>(context);
    ++state.allocation_calls;
    if (state.fail_next_allocation) {
        state.fail_next_allocation = false;
        return nullptr;
    }
    const size_t actual_alignment = alignment < alignof(aligned_allocation_header)
        ? alignof(aligned_allocation_header) : alignment;
    if (actual_alignment > SIZE_MAX - sizeof(aligned_allocation_header) + 1)
        return nullptr;
    const size_t extra = sizeof(aligned_allocation_header) + actual_alignment - 1;
    if (bytes > SIZE_MAX - extra) return nullptr;
    void *base = std::malloc(bytes + extra);
    if (!base) return nullptr;
    const uintptr_t start = reinterpret_cast<uintptr_t>(base) +
        sizeof(aligned_allocation_header);
    const uintptr_t aligned = (start + actual_alignment - 1) &
        ~(static_cast<uintptr_t>(actual_alignment) - 1);
    auto *header = reinterpret_cast<aligned_allocation_header *>(aligned) - 1;
    header->base = base;
    header->size = bytes;
    header->alignment = alignment;
    header->magic = aligned_allocation_magic;
    ++state.allocated;
    ++state.scope_allocations[static_cast<unsigned>(scope)];
    assert(!(aligned & (alignment - 1)));
    return reinterpret_cast<void *>(aligned);
}

static VKAPI_ATTR void VKAPI_CALL aligned_free(void *context, void *memory)
{
    if (!memory) return;
    auto &state = *static_cast<aligned_allocator_state *>(context);
    auto *header = reinterpret_cast<aligned_allocation_header *>(memory) - 1;
    assert(header->magic == aligned_allocation_magic);
    void *base = header->base;
    header->magic = 0;
    ++state.freed;
    std::free(base);
}

static VKAPI_ATTR void *VKAPI_CALL aligned_reallocate(void *context, void *original,
    size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{
    assert(alignment && !(alignment & (alignment - 1)) &&
        static_cast<unsigned>(scope) < 5);
    if (!bytes) {
        aligned_free(context, original);
        return nullptr;
    }
    if (!original) return aligned_allocate(context, bytes, alignment, scope);
    auto *old_header = reinterpret_cast<aligned_allocation_header *>(original) - 1;
    assert(old_header->magic == aligned_allocation_magic &&
        old_header->alignment == alignment);
    auto &state = *static_cast<aligned_allocator_state *>(context);
    if (state.fail_next_reallocation) {
        state.fail_next_reallocation = false;
        return nullptr;
    }
    const size_t old_size = old_header->size;
    auto *replacement = static_cast<unsigned char *>(aligned_allocate(context, bytes,
        alignment, scope));
    if (!replacement) return nullptr;
    std::memcpy(replacement, original, old_size < bytes ? old_size : bytes);
    aligned_free(context, original);
    ++state.reallocated;
    return replacement;
}

static size_t aligned_allocation_size(const void *memory)
{
    const auto *header = reinterpret_cast<const aligned_allocation_header *>(memory) - 1;
    assert(header->magic == aligned_allocation_magic);
    return header->size;
}

static VKAPI_ATTR void *VKAPI_CALL compatible_aligned_allocate(void *context,
    size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{ return aligned_allocate(context, bytes, alignment, scope); }
static VKAPI_ATTR void *VKAPI_CALL compatible_aligned_reallocate(void *context,
    void *original, size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{ return aligned_reallocate(context, original, bytes, alignment, scope); }
static VKAPI_ATTR void VKAPI_CALL compatible_aligned_free(void *context, void *memory)
{ aligned_free(context, memory); }

struct shader_module_allocator_state {
    uint32_t allocation_count, free_count, fail_at;
    void *allocations[8];
    size_t sizes[8], alignments[8];
    bool fail_reallocation;
};
static bool shader_module_valid_alignment(size_t alignment)
{
    return alignment && !(alignment & (alignment - 1));
}
static bool shader_module_valid_scope(VkSystemAllocationScope scope)
{
    return scope == VK_SYSTEM_ALLOCATION_SCOPE_COMMAND ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_OBJECT ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_CACHE ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_DEVICE ||
        scope == VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE;
}
static size_t shader_module_effective_alignment(size_t alignment)
{
    return alignment < sizeof(void *) ? sizeof(void *) : alignment;
}
static VKAPI_ATTR void *VKAPI_CALL shader_module_allocate(void *context, size_t bytes,
    size_t alignment, VkSystemAllocationScope scope)
{
    auto *state = static_cast<shader_module_allocator_state *>(context);
    assert(shader_module_valid_scope(scope) && shader_module_valid_alignment(alignment));
    const uint32_t slot = state->allocation_count++;
    assert(slot < 8);
    state->sizes[slot] = bytes;
    state->alignments[slot] = shader_module_effective_alignment(alignment);
    state->allocations[slot] = nullptr;
    if (slot == state->fail_at) return nullptr;
    void *memory = _aligned_malloc(bytes ? bytes : 1, state->alignments[slot]);
    state->allocations[slot] = memory;
    return memory;
}
static VKAPI_ATTR void VKAPI_CALL shader_module_free(void *context, void *memory)
{
    if (!memory) return;
    auto *state = static_cast<shader_module_allocator_state *>(context);
    ++state->free_count;
    for (uint32_t i = 0; i < state->allocation_count; ++i) {
        if (state->allocations[i] == memory) {
            state->allocations[i] = nullptr;
            state->sizes[i] = 0;
            state->alignments[i] = 0;
            break;
        }
    }
    _aligned_free(memory);
}
static void assert_shader_module_allocations_released(
    const shader_module_allocator_state &state)
{
    for (uint32_t i = 0; i < state.allocation_count; ++i)
        assert(!state.allocations[i]);
}
static VKAPI_ATTR void *VKAPI_CALL shader_module_reallocate(void *context, void *original,
    size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{
    assert(shader_module_valid_scope(scope) && shader_module_valid_alignment(alignment));
    if (!bytes) {
        shader_module_free(context, original);
        return nullptr;
    }
    if (!original)
        return shader_module_allocate(context, bytes, alignment, scope);
    auto *state = static_cast<shader_module_allocator_state *>(context);
    uint32_t slot = UINT32_MAX;
    for (uint32_t i = 0; i < state->allocation_count; ++i) {
        if (state->allocations[i] == original) { slot = i; break; }
    }
    assert(slot != UINT32_MAX);
    if (state->fail_reallocation) return nullptr;
    const size_t old_size = state->sizes[slot];
    const size_t effective_alignment = shader_module_effective_alignment(alignment);
    const size_t allocation_alignment = state->alignments[slot] > effective_alignment ?
        state->alignments[slot] : effective_alignment;
    void *memory = _aligned_malloc(bytes, allocation_alignment);
    if (!memory) return nullptr;
    std::memcpy(memory, original, old_size < bytes ? old_size : bytes);
    _aligned_free(original);
    state->allocations[slot] = memory;
    state->sizes[slot] = bytes;
    state->alignments[slot] = allocation_alignment;
    return memory;
}
static VKAPI_ATTR void *VKAPI_CALL shader_module_wrapper_allocate(void *context,
    size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{
    return shader_module_allocate(context, bytes, alignment, scope);
}
static VKAPI_ATTR void *VKAPI_CALL shader_module_wrapper_reallocate(void *context,
    void *original, size_t bytes, size_t alignment, VkSystemAllocationScope scope)
{
    return shader_module_reallocate(context, original, bytes, alignment, scope);
}
static VKAPI_ATTR void VKAPI_CALL shader_module_wrapper_free(void *context, void *memory)
{
    shader_module_free(context, memory);
}

static void test_shader_module_reallocation_contract(void)
{
    shader_module_allocator_state state{};
    state.fail_at = UINT32_MAX;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = shader_module_allocate;
    allocator.pfnReallocation = shader_module_reallocate;
    allocator.pfnFree = shader_module_free;
    const VkSystemAllocationScope scopes[] = {VK_SYSTEM_ALLOCATION_SCOPE_OBJECT,
        VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE,
        VK_SYSTEM_ALLOCATION_SCOPE_COMMAND, VK_SYSTEM_ALLOCATION_SCOPE_CACHE};
    for (VkSystemAllocationScope scope : scopes) {
        void *memory = allocator.pfnReallocation(allocator.pUserData, nullptr, 32,
            64, scope);
        assert(memory && reinterpret_cast<uintptr_t>(memory) % 64 == 0);
        const uint32_t slot = state.allocation_count - 1;
        assert(state.sizes[slot] == 32 && state.alignments[slot] == 64);
        std::memset(memory, 0x5a, 32);
        state.fail_reallocation = true;
        assert(!allocator.pfnReallocation(allocator.pUserData, memory, 96, 128, scope));
        assert(state.allocations[slot] == memory && state.sizes[slot] == 32 &&
            state.alignments[slot] == 64);
        for (size_t i = 0; i < 32; ++i)
            assert(static_cast<unsigned char *>(memory)[i] == 0x5a);
        state.fail_reallocation = false;
        memory = allocator.pfnReallocation(allocator.pUserData, memory, 96, 128, scope);
        assert(memory && reinterpret_cast<uintptr_t>(memory) % 128 == 0 &&
            state.allocations[slot] == memory && state.sizes[slot] == 96 &&
            state.alignments[slot] == 128);
        for (size_t i = 0; i < 32; ++i)
            assert(static_cast<unsigned char *>(memory)[i] == 0x5a);
        assert(!allocator.pfnReallocation(allocator.pUserData, memory, 0, 128, scope));
        assert(!state.allocations[slot]);
    }
    state.fail_at = state.allocation_count;
    assert(!allocator.pfnReallocation(allocator.pUserData, nullptr, 24, 64,
        VK_SYSTEM_ALLOCATION_SCOPE_DEVICE));
    assert(state.free_count == sizeof(scopes) / sizeof(scopes[0]));
    assert_shader_module_allocations_released(state);
    assert(!allocator.pfnReallocation(allocator.pUserData, nullptr, 0, 64,
        VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE));
}

static const uint32_t shader_module_fixture[] = {
        0x07230203u, 0x00010000u, 0x00070000u, 0x00000010u, 0x00000000u, 0x00020011u,
        0x00000001u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x00000004u,
        0x00000001u, 0x64616873u, 0x00000065u, 0x00000002u, 0x00000003u, 0x00030010u,
        0x00000001u, 0x00000007u, 0x00040047u, 0x00000002u, 0x0000001eu, 0x00000000u,
        0x00040047u, 0x00000003u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000004u,
        0x00030021u, 0x00000005u, 0x00000004u, 0x00030016u, 0x00000006u, 0x00000020u,
        0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u,
        0x00000001u, 0x00000007u, 0x00040020u, 0x00000009u, 0x00000003u, 0x00000007u,
        0x0004003bu, 0x00000008u, 0x00000002u, 0x00000001u, 0x0004003bu, 0x00000009u,
        0x00000003u, 0x00000003u, 0x0004002bu, 0x00000006u, 0x0000000au, 0x3f000000u,
        0x0004002bu, 0x00000006u, 0x0000000bu, 0x3f800000u, 0x0007002cu, 0x00000007u,
        0x0000000cu, 0x0000000au, 0x0000000au, 0x0000000au, 0x0000000bu, 0x00050036u,
        0x00000004u, 0x00000001u, 0x00000000u, 0x00000005u, 0x000200f8u, 0x0000000du,
        0x0004003du, 0x00000007u, 0x0000000eu, 0x00000002u, 0x00050085u, 0x00000007u,
        0x0000000fu, 0x0000000eu, 0x0000000cu, 0x0003003eu, 0x00000003u, 0x0000000fu,
        0x000100fdu, 0x00010038u,
};


static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{
    trace += 'A';
    const bool second = fixture_multi_adapter &&
        args->AdapterLuid.LowPart == second_luid.LowPart &&
        args->AdapterLuid.HighPart == second_luid.HighPart;
    assert((second || (args->AdapterLuid.LowPart == luid.LowPart &&
        args->AdapterLuid.HighPart == luid.HighPart)));
    fixture_adapter_handle = second ? 111 : 11;
    fixture_device_handle = second ? 222 : 22;
    fixture_context_handle = second ? 333 : 33;
    assert(args->hAdapter == 0);
    if (missing_handle != 'A')
        const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = fixture_adapter_handle;
    return fail == 'A' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static UINT extra_graphics_features, extra_graphics_features2;
static bool legacy_copy_pitch;
static UINT expected_graphics_buffer_width;
static const osvgpu_umd_adapter_info *query_override;

static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    trace += 'Q';
    assert(args->hAdapter == fixture_adapter_handle && args->Type == KMTQAITYPE_UMDRIVERPRIVATE);
    assert(args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info));
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    assert(info && !info->magic && !info->features);
    if (query_override) {
        *info = *query_override;
        return STATUS_SUCCESS;
    }
    info->magic = wrong_identity ? 0 : OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    info->features = disable_copy ? 0 : OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
    info->features |= extra_graphics_features;
    info->reserved = extra_graphics_features2;
    if (!disable_copy && !legacy_copy_pitch)
        info->reserved |= OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
    return fail == 'Q' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY query_adapter_profile(const D3DKMT_QUERYADAPTERINFO *args)
{
    const NTSTATUS status = query_adapter(args);
    if (fixture_graphics_capable)
        static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData)->features |=
            OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    return status;
}

static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{
    trace += 'D';
    assert(args->hAdapter == fixture_adapter_handle && args->hDevice == 0);
    assert(!args->Flags.LegacyMode && !args->Flags.DisableGpuTimeout);
    if (missing_handle != 'D')
        args->hDevice = fixture_device_handle;
    return fail == 'D' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    trace += 'C';
    assert(args->hDevice == fixture_device_handle && args->hContext == 0);
    assert(args->ClientHint == D3DKMT_CLIENTHINT_VULKAN);
    assert(args->NodeOrdinal == 0 && args->EngineAffinity == 0 && args->Flags.Value == 0);
    assert(!args->pPrivateDriverData && !args->PrivateDriverDataSize);
    if (missing_handle != 'C')
        args->hContext = fixture_context_handle;
    active_command = &command;
    active_refs = refs;
    render_round = 0;
    args->pCommandBuffer = &command;
    args->CommandBufferSize = short_context ? sizeof(command) - 1 : sizeof(command);
    args->pAllocationList = refs;
    args->AllocationListSize = allocation_slots;
    if (fixture_graphics_capable || extra_graphics_features || (query_override &&
        ((query_override->reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE) ||
         (query_override->features & (OSVGPU_UMD_FEATURE_SPIRV_SUBMIT |
             OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS))))) {
        static osvgpu_wddm_spirv_uniform_draw cap_command;
        // The capability fixture also negotiates D16 draws with uniforms.
        static D3DDDI_ALLOCATIONLIST cap_refs[OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS];
        args->pCommandBuffer = &cap_command;
        args->CommandBufferSize = sizeof(cap_command);
        args->pAllocationList = cap_refs;
        args->AllocationListSize = RTL_NUMBER_OF(cap_refs);
    }
    return fail == 'C' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static void check_backing(unsigned index, DWORD expected)
{
    MEMORY_BASIC_INFORMATION memory{};
    assert(backing_pages[index]);
    assert(VirtualQuery(backing_pages[index], &memory, sizeof(memory)) && memory.State == expected);
}

static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    if (buffer_api_mode) {
        trace += 'B';
        if (observed_primary) {
            assert(osvgpu_vulkan_fixture_pending_occurrences(observed_primary) == 1);
            assert(osvgpu_vulkan_fixture_pending_occurrences(observed_repeated) == observed_repeated_count);
            if (observed_fence) assert(osvgpu_vulkan_fixture_fence_in_flight(observed_fence));
            ++observed_pending_calls;
            if (submit_input_to_clear) {
                *submit_input_to_clear = VK_NULL_HANDLE;
                submit_input_to_clear = nullptr;
            }
        }
        assert(args->hDevice == fixture_device_handle && args->NumAllocations == 1 && api_resource_count < 64);
        assert(!args->Flags.CreateResource && !args->Flags.CreateShared && !args->hResource);
        auto &info = args->pAllocationInfo[0];
        const auto *desc = static_cast<const osvgpu_umd_resource_desc *>(info.pPrivateDriverData);
        assert(info.pSystemMem && desc && info.PrivateDriverDataSize == sizeof(*desc));
        assert(desc->magic == OSVGPU_UMD_RESOURCE_MAGIC &&
            desc->version == OSVGPU_UMD_RESOURCE_VERSION && desc->size == sizeof(*desc));
        if (fixture_graphics_capable && desc->format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM)
            assert(!desc->flags && desc->width == 32 && desc->height == 24 &&
                desc->pitch >= desc->width * 4 &&
                desc->pitch * desc->height <= desc->allocation_bytes &&
                !(desc->allocation_bytes & 4095u));
        else {
            assert(desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && !desc->format &&
                desc->height == 1 && desc->pitch == desc->allocation_bytes &&
                !(desc->pitch & 4095u));
            assert(desc->width == (expected_graphics_buffer_width ?
                expected_graphics_buffer_width : desc->pitch));
        }
        assert(desc->user_address == reinterpret_cast<ULONG_PTR>(info.pSystemMem) &&
            !(desc->user_address & 4095u));
        const D3DKMT_HANDLE handle = static_cast<D3DKMT_HANDLE>(100 + api_resource_count);
        api_resources[api_resource_count++] = api_resource{handle,
            const_cast<unsigned char *>(static_cast<const unsigned char *>(info.pSystemMem)),
            desc->allocation_bytes, 0, true};
        if (partial_buffer_create || api_resource_count == fail_buffer_create_at_count) {
            info.hAllocation = handle;
            return STATUS_ACCESS_DENIED;
        }
        info.hAllocation = handle;
        auto *mutable_desc = static_cast<osvgpu_umd_resource_desc *>(info.pPrivateDriverData);
        mutable_desc->gpu_virtual_address = 0x10000000ull +
            static_cast<uint64_t>(api_resource_count - 1) * 0x01000000ull;
        api_resources[api_resource_count - 1].gpu_virtual_address =
            mutable_desc->gpu_virtual_address;
        return STATUS_SUCCESS;
    }
    if (expect_blit_staging && blit_staging_creates == 0 && trace.back() == 'T') {
        auto &staging = args->pAllocationInfo[0];
        assert(args->NumAllocations == 1 && !staging.hAllocation && staging.pSystemMem);
        blit_staging_page = static_cast<const unsigned char *>(staging.pSystemMem);
        staging.hAllocation = 46;
        ++blit_staging_creates;
        return STATUS_SUCCESS;
    }
    const bool second = trace.back() == 'S';
    const char step = second ? 'T' : 'S';
    trace += step;
    assert(args->hDevice == fixture_device_handle && args->NumAllocations == 1);
    assert(!args->Flags.CreateResource && !args->Flags.CreateShared && !args->hResource);
    auto &info = args->pAllocationInfo[0];
    const auto *desc = static_cast<const osvgpu_umd_resource_desc *>(info.pPrivateDriverData);
    assert(!info.hAllocation && info.pSystemMem);
    assert(info.PrivateDriverDataSize == sizeof(*desc));
    assert(desc->magic == OSVGPU_UMD_RESOURCE_MAGIC && desc->size == sizeof(*desc));
    assert(desc->version == OSVGPU_UMD_RESOURCE_VERSION && desc->height == 1);
    assert(desc->width == 4096 && desc->pitch == 4096 && desc->allocation_bytes == 4096);
    assert(desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && !desc->format && !desc->gpu_virtual_address);
    assert(desc->user_address == reinterpret_cast<ULONG_PTR>(info.pSystemMem));
    const auto *backing = static_cast<const char *>(info.pSystemMem);
    assert(reinterpret_cast<ULONG_PTR>(backing) % 4096 == 0);
    if (second)
        assert(backing != backing_pages[0]);
    backing_pages[second] = backing;
    if (missing_handle != step)
        info.hAllocation = second ? 45 : 44;
    return fail == step ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    assert(args->hDevice == fixture_device_handle && args->AllocationCount == 1 && !args->hResource);
    const auto allocation = *args->phAllocationList;
    if (buffer_api_mode) {
        trace += 'b';
        auto *resource = find_api_resource(allocation);
        assert(resource && args->Flags.SynchronousDestroy && !args->Flags.AssumeNotInUse);
        MEMORY_BASIC_INFORMATION memory{};
        assert(VirtualQuery(resource->backing, &memory, sizeof(memory)) &&
            memory.State == MEM_COMMIT);
        if (invalid_buffer_destroy) return STATUS_INVALID_HANDLE;
        if (fail_buffer_destroy) return STATUS_DEVICE_BUSY;
        resource->live = false;
        return STATUS_SUCCESS;
    }
    if (allocation == 46) {
        MEMORY_BASIC_INFORMATION memory{};
        assert(expect_blit_staging && VirtualQuery(blit_staging_page, &memory, sizeof(memory)) &&
            memory.State == MEM_COMMIT);
        ++blit_staging_destroys;
        return STATUS_SUCCESS;
    }
    assert(allocation == 44 || allocation == 45);
    const char step = allocation == 44 ? 's' : 't';
    trace += step;
    // Backing must still be committed during allocation teardown.
    assert(args->Flags.SynchronousDestroy && !args->Flags.AssumeNotInUse);
    check_backing(allocation == 45, MEM_COMMIT);
    if (invalid_teardown == step)
        return STATUS_INVALID_HANDLE;
    return fail == step || (allocation == 45 && busy_destination) ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *args)
{
    trace += 'c';
    assert(args->hContext == fixture_context_handle);
    if (invalid_teardown == 'c')
        return STATUS_INVALID_HANDLE;
    return fail == 'c' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *args)
{
    trace += 'd';
    assert(args->hDevice == fixture_device_handle);
    if (invalid_teardown == 'd')
        return STATUS_INVALID_HANDLE;
    return fail == 'd' || fail_cleanup ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *args)
{
    trace += 'a';
    assert(args->hAdapter == fixture_adapter_handle);
    if (invalid_teardown == 'a')
        return STATUS_INVALID_HANDLE;
    return fail == 'a' || fail_cleanup ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    if (timeline_render_release) {
        assert(InterlockedIncrement(&timeline_render_count) == 1);
        assert(SetEvent(timeline_render_entered));
        assert(WaitForSingleObject(timeline_render_release, 30000) == WAIT_OBJECT_0);
    }
    trace += 'R';
    assert(args->hContext == fixture_context_handle && args->AllocationCount == 2 && !args->PatchLocationCount);
    const D3DKMT_RENDERFLAGS flags{};
    assert(!std::memcmp(&args->Flags, &flags, sizeof(flags)));
    assert(!args->CommandOffset && args->CommandLength == sizeof(command));
    assert(args->NewCommandBufferSize == sizeof(command) && args->NewAllocationListSize == 2);
    if (expect_blit_staging) {
        // The blit test cleared every command buffer and list, so the ones
        // that are filled in are those the driver wrote for this packet.
        const osvgpu_wddm_buffer_copy &packet = command.magic ? command :
            command_next.magic ? command_next : command_final;
        const D3DDDI_ALLOCATIONLIST *list = refs[0].hAllocation ? refs :
            refs_next[0].hAllocation ? refs_next : refs_final;
        assert(packet.magic == OSVGPU_WDDM_COMMAND_MAGIC &&
            packet.version == OSVGPU_WDDM_COMMAND_VERSION && packet.size == sizeof(packet) &&
            packet.operation == OSVGPU_WDDM_COMMAND_COPY_BUFFER);
        assert(list[0].hAllocation == 46 && !list[0].Value && list[1].hAllocation == 45 &&
            list[1].Value == 1);
        assert(!packet.source_offset && !packet.destination_offset && packet.bytes == 1);
        check_backing(1, MEM_COMMIT);
        *static_cast<unsigned char *>(const_cast<void *>(backing_pages[1])) =
            blit_staging_page[0];
        ++blit_staging_renders;
        if (!render_round++) {
            args->pNewCommandBuffer = &command_next;
            args->pNewAllocationList = refs_next;
        } else {
            args->pNewCommandBuffer = &command_final;
            args->pNewAllocationList = refs_final;
        }
        args->NewCommandBufferSize = short_next_buffers ? sizeof(command) - 1 : sizeof(command);
        args->NewAllocationListSize = short_next_buffers ? 1 : 2;
        active_command = static_cast<osvgpu_wddm_buffer_copy *>(args->pNewCommandBuffer);
        active_refs = args->pNewAllocationList;
        return STATUS_SUCCESS;
    }
    assert(active_command->magic == OSVGPU_WDDM_COMMAND_MAGIC &&
        active_command->version == OSVGPU_WDDM_COMMAND_VERSION);
    assert(active_command->size == sizeof(command) && active_command->operation == OSVGPU_WDDM_COMMAND_COPY_BUFFER);
    if (buffer_api_mode) {
        assert(!active_refs[0].Value && active_refs[1].Value == 1);
        auto *source = find_api_resource(active_refs[0].hAllocation);
        auto *destination = find_api_resource(active_refs[1].hAllocation);
        assert(api_expected_copy_index < api_expected_copy_count);
        const auto expected = api_expected_copies[api_expected_copy_index++];
        assert(active_command->source_offset == expected.source_offset &&
            active_command->destination_offset == expected.destination_offset &&
            active_command->bytes == expected.bytes);
        if (copy2_payload_mode) {
            assert(copy2_payload_index < copy2_payload_count);
            const auto payload = copy2_payload_expected[copy2_payload_index++];
            assert(payload.source_offset == expected.source_offset &&
                payload.destination_offset == expected.destination_offset &&
                payload.bytes == expected.bytes);
        }
        assert(source && destination && source->bytes >= active_command->source_offset +
            active_command->bytes && destination->bytes >= active_command->destination_offset +
            active_command->bytes);
        if (simulate_ranged_copy)
            std::memcpy(destination->backing + active_command->destination_offset,
                source->backing + active_command->source_offset, active_command->bytes);
        if (!render_round++) {
            args->pNewCommandBuffer = &command_next;
            args->pNewAllocationList = refs_next;
        } else {
            args->pNewCommandBuffer = &command_final;
            args->pNewAllocationList = refs_final;
        }
        args->NewCommandBufferSize = short_next_buffers ? sizeof(command) - 1 : sizeof(command);
        args->NewAllocationListSize = short_next_buffers ? 1 : 2;
        active_command = static_cast<osvgpu_wddm_buffer_copy *>(args->pNewCommandBuffer);
        active_refs = args->pNewAllocationList;
        return STATUS_SUCCESS;
    }
    if (active_command->source_offset != expected_source_offset ||
        active_command->destination_offset != expected_destination_offset ||
        active_command->bytes != expected_copy_bytes)
        std::printf("render copy got %u/%u/%u expected %u/%u/%u\n",
            active_command->source_offset, active_command->destination_offset,
            active_command->bytes, expected_source_offset,
            expected_destination_offset, expected_copy_bytes);
    std::fflush(stdout);
    assert(active_command->source_offset == expected_source_offset &&
        active_command->destination_offset == expected_destination_offset &&
        active_command->bytes == expected_copy_bytes);
    assert(active_refs[0].hAllocation == 44 && !active_refs[0].Value);
    assert(active_refs[1].hAllocation == 45 && active_refs[1].Value == 1);
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    assert(std::memcmp(backing_pages[0], backing_pages[1], sizeof(cpu_mapping)) != 0);
    if (fail == 'R') return STATUS_ACCESS_DENIED;
    if (simulate_ranged_copy)
        std::memcpy(static_cast<unsigned char *>(const_cast<void *>(backing_pages[1])) +
            active_command->destination_offset,
            static_cast<const unsigned char *>(backing_pages[0]) +
            active_command->source_offset, active_command->bytes);
    if (!render_round++) {
        args->pNewCommandBuffer = &command_next;
        args->pNewAllocationList = refs_next;
    } else {
        args->pNewCommandBuffer = &command_final;
        args->pNewAllocationList = refs_final;
    }
    args->NewCommandBufferSize = short_next_buffers ? sizeof(command) - 1 : sizeof(command);
    args->NewAllocationListSize = short_next_buffers ? 1 : 2;
    active_command = static_cast<osvgpu_wddm_buffer_copy *>(args->pNewCommandBuffer);
    active_refs = args->pNewAllocationList;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    trace += 'F';
    assert(!args->ObjectCount && !args->ObjectHandleArray && args->BroadcastContextCount == 1);
    assert(args->BroadcastContextArray && *args->BroadcastContextArray == fixture_context_handle);
    assert(args->Flags.EnqueueCpuEvent && !args->Flags.SignalAtSubmission && args->CpuEventHandle);
    if (fail == 'F')
        return STATUS_NOT_SUPPORTED;
    assert(WaitForSingleObject(args->CpuEventHandle, 0) == WAIT_TIMEOUT);
    if (!skip_signal)
        assert(SetEvent(args->CpuEventHandle));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    trace += 'L';
    assert(args->hDevice == fixture_device_handle && args->hAllocation == 45);
    assert(args->Flags.ReadOnly && args->Flags.LockEntire && !args->Flags.IgnoreSync);
    if (fail == 'L')
        return STATUS_ACCESS_DENIED;
    // Model a separate CPU mapping. The allocation backing itself remains poisoned.
    std::memcpy(cpu_mapping, backing_pages[0], sizeof(cpu_mapping));
    if (bad_readback)
        cpu_mapping[3072] ^= 1;
    args->pData = cpu_mapping;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *args)
{
    trace += 'U';
    assert(args->hDevice == fixture_device_handle && args->NumAllocations == 1 && *args->phAllocations == 45);
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    return fail == 'U' ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

extern const osvgpu_wddm_calls fixture_wddm_calls{open_adapter, query_adapter_profile, create_device,
    create_context, create_allocation, destroy_allocation,
    destroy_context, destroy_device, close_adapter, render, signal, lock, unlock};

bool fixture_wddm_candidate(LUID candidate)
{
    return (candidate.LowPart == luid.LowPart && candidate.HighPart == luid.HighPart) ||
        (fixture_multi_adapter && candidate.LowPart == second_luid.LowPart &&
         candidate.HighPart == second_luid.HighPart);
}

bool fixture_wddm_adapter_at(uint32_t index, LUID *out, bool *candidate)
{
    if (!fixture_multi_adapter) {
        if (index) return false;
        *out = luid;
        *candidate = true;
        return true;
    }
    if (!index) {
        *out = luid;
        *candidate = true;
        return true;
    }
    if (index < 11) {
        *out = {0x30000000u + index, 42};
        *candidate = false;
        return true;
    }
    if (index == 11) {
        if (fixture_hide_second_adapter) return false;
        *out = second_luid;
        *candidate = true;
        return true;
    }
    return false;
}

bool fixture_wddm_probe_enabled(LUID candidate)
{
    const bool first = candidate.LowPart == luid.LowPart && candidate.HighPart == luid.HighPart;
    const bool second = candidate.LowPart == second_luid.LowPart &&
        candidate.HighPart == second_luid.HighPart;
    return !(fixture_fail_first_probe && first) && !(fixture_fail_second_probe && second);
}

static bool discovery_adapter_at(void *, uint32_t index, LUID *out, bool *candidate,
    bool *failed)
{
    ++fixture_discovery_adapter_calls;
    *failed = false;
    if (fixture_distinct_discovery_luids) {
        if (!index) {
            const uint32_t low_part = fixture_fail_after_distinct_luid
                ? 0x70000000u + fixture_distinct_discovery_luid_index++
                : fixture_distinct_discovery_success_luid;
            *out = {low_part, 77};
            *candidate = true;
            return true;
        }
        if (index == 1 && fixture_fail_after_distinct_luid) {
            *failed = true;
            return false;
        }
        return false;
    }
    if (index == fixture_discovery_failure_index) {
        *failed = true;
        return false;
    }
    return fixture_wddm_adapter_at(index, out, candidate);
}

static NTSTATUS discovery_probe(void *, LUID candidate)
{
    ++fixture_discovery_probe_calls;
    if (fixture_distinct_discovery_luids && candidate.HighPart == 77 &&
        candidate.LowPart >= 0x70000000u)
        return STATUS_SUCCESS; // Discovery-only synthetic probe; no WDDM/GPU claim.
    if (!fixture_wddm_candidate(candidate) || !fixture_wddm_probe_enabled(candidate))
        return STATUS_NOT_SUPPORTED;
    osvgpu_wddm_probe_state probe{};
    return osvgpu_probe_wddm_queue(candidate, probe, fixture_wddm_calls);
}

static bool discovery_identity(void *, LUID candidate, unsigned char device_uuid[16],
    unsigned char driver_uuid[16])
{
    // These explicit fixture identities model a stable platform identity
    // source. They are intentionally unrelated to the synthetic runtime LUID.
    static const unsigned char first_device[16] = {
        0x91,0x31,0x72,0x14,0x55,0x26,0x87,0x38,0x49,0x5a,0x6b,0x7c,0x8d,0x9e,0xaf,0xb0};
    static const unsigned char second_device[16] = {
        0x02,0x43,0x64,0x85,0xa6,0xc7,0xe8,0x19,0x2a,0x3b,0x4c,0x5d,0x6e,0x7f,0x80,0x91};
    static const unsigned char driver[16] = {
        0x76,0x6b,0x64,0x72,0x2d,0x75,0x75,0x69,0x64,0x2d,0x76,0x31,0x00,0x00,0x00,0x01};
    const unsigned char *device = nullptr;
    if (candidate.LowPart == luid.LowPart && candidate.HighPart == luid.HighPart)
        device = first_device;
    else if (candidate.LowPart == second_luid.LowPart && candidate.HighPart == second_luid.HighPart)
        device = second_device;
    if (!device) return false;
    std::memcpy(device_uuid, device, 16);
    std::memcpy(driver_uuid, driver, 16);
    return true;
}

static const osvgpu_vulkan_discovery_backend fixture_discovery_backend{
    nullptr, discovery_adapter_at, discovery_probe, discovery_identity};

using enumerate_luid_fn = VkResult (VKAPI_PTR *)(VkInstance, LUID, uint32_t *, VkPhysicalDevice *);
using test_properties2_fn = void (WINAPI *)(VkPhysicalDevice, VkPhysicalDeviceProperties2 *);
using enable_external_fixture_fn = VkResult (WINAPI *)(VkInstance, VkPhysicalDevice);
using physical_device_proc_addr_fn = PFN_GetPhysicalDeviceProcAddr;

static void test_stable_physical_device_identity(PFN_vkGetInstanceProcAddr gipa,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *),
    test_properties2_fn get_properties2_for_test,
    enable_external_fixture_fn enable_external_fixture)
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    const auto enumerate_luid = reinterpret_cast<enumerate_luid_fn>(
        gipa(nullptr, "vk_icdEnumerateAdapterPhysicalDevices"));
    assert(create && enumerate_luid && set_backend && get_properties2_for_test &&
        enable_external_fixture);
    const char *enabled[] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.enabledExtensionCount = 1;
    create_info.ppEnabledExtensionNames = enabled;
    VkPhysicalDeviceIDProperties ids[2]{};
    const bool old_multi_adapter = fixture_multi_adapter;
    fixture_multi_adapter = true;
    VkPhysicalDeviceIDProperties other_adapter_ids{};
    for (uint32_t scan = 0; scan < 2; ++scan) {
        VkInstance instance{};
        assert(create(&create_info, nullptr, &instance) == VK_SUCCESS && instance);
        const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
            gipa(instance, "vkDestroyInstance"));
        assert(destroy);
        set_backend(instance, &fixture_discovery_backend);
        VkPhysicalDevice physical{};
        uint32_t count = 1;
        assert(enumerate_luid(instance, luid, &count, &physical) == VK_SUCCESS &&
            count == 1 && physical);
        ids[scan].sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkBaseOutStructure unknown{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        ids[scan].pNext = &unknown;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &ids[scan];
        get_properties2_for_test(physical, &properties);
        assert(ids[scan].pNext == &unknown && unknown.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO &&
            unknown.pNext == nullptr);
        if (!scan) {
            VkPhysicalDevice other{};
            count = 1;
            assert(enumerate_luid(instance, second_luid, &count, &other) == VK_SUCCESS &&
                count == 1 && other);
            other_adapter_ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
            VkPhysicalDeviceProperties2 other_properties{};
            other_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            other_properties.pNext = &other_adapter_ids;
            get_properties2_for_test(other, &other_properties);
        }
        destroy(instance, nullptr);
    }
    fixture_multi_adapter = old_multi_adapter;
    static const unsigned char expected_device[16] = {
        0x91,0x31,0x72,0x14,0x55,0x26,0x87,0x38,0x49,0x5a,0x6b,0x7c,0x8d,0x9e,0xaf,0xb0};
    static const unsigned char expected_driver[16] = {
        0x76,0x6b,0x64,0x72,0x2d,0x75,0x75,0x69,0x64,0x2d,0x76,0x31,0x00,0x00,0x00,0x01};
    assert(std::memcmp(ids[0].deviceUUID, expected_device, 16) == 0);
    assert(std::memcmp(ids[1].deviceUUID, expected_device, 16) == 0);
    assert(std::memcmp(ids[0].driverUUID, expected_driver, 16) == 0);
    assert(std::memcmp(ids[1].driverUUID, expected_driver, 16) == 0);
    assert(std::memcmp(ids[0].deviceUUID, other_adapter_ids.deviceUUID, 16) != 0);
    assert(ids[0].deviceLUIDValid == VK_TRUE && ids[1].deviceLUIDValid == VK_TRUE);
    unsigned char expected_luid[VK_LUID_SIZE]{};
    std::memcpy(expected_luid, &luid, sizeof(luid));
    assert(std::memcmp(ids[0].deviceLUID, expected_luid, VK_LUID_SIZE) == 0);
    assert(std::memcmp(ids[1].deviceLUID, expected_luid, VK_LUID_SIZE) == 0);
    assert(ids[0].deviceNodeMask == 1 && ids[1].deviceNodeMask == 1);
    VkInstance no_identity_instance{};
    assert(create(&create_info, nullptr, &no_identity_instance) == VK_SUCCESS &&
        no_identity_instance);
    auto no_identity_backend = fixture_discovery_backend;
    no_identity_backend.identity = nullptr;
    set_backend(no_identity_instance, &no_identity_backend);
    VkPhysicalDevice no_identity_physical{};
    uint32_t no_identity_count = 1;
    assert(enumerate_luid(no_identity_instance, luid, &no_identity_count,
        &no_identity_physical) == VK_SUCCESS && no_identity_count == 1 && no_identity_physical);
    VkPhysicalDeviceIDProperties no_identity{};
    no_identity.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 no_identity_properties{};
    no_identity_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    no_identity_properties.pNext = &no_identity;
    get_properties2_for_test(no_identity_physical, &no_identity_properties);
    static const unsigned char zero_uuid[VK_UUID_SIZE]{};
    assert(!std::memcmp(no_identity.deviceUUID, zero_uuid, sizeof(zero_uuid)) &&
        !std::memcmp(no_identity.driverUUID, zero_uuid, sizeof(zero_uuid)) &&
        no_identity.deviceLUIDValid == VK_TRUE &&
        !std::memcmp(no_identity.deviceLUID, expected_luid, sizeof(expected_luid)));
    assert(enable_external_fixture(no_identity_instance, no_identity_physical) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(!gipa(no_identity_instance, "vkGetPhysicalDeviceExternalBufferPropertiesKHR"));
    const auto destroy_no_identity = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(no_identity_instance, "vkDestroyInstance"));
    assert(destroy_no_identity);
    destroy_no_identity(no_identity_instance, nullptr);
    std::puts("PASS Vulkan physical-device identity fixture is stable across instance scans and reports resolved LUID");
}

static void test_external_capability_handlers(VkInstance instance, VkPhysicalDevice physical,
    PFN_vkGetInstanceProcAddr gipa, physical_device_proc_addr_fn pdpa,
    enable_external_fixture_fn enable_fixture)
{
    assert(instance && physical && gipa && pdpa && enable_fixture);
    const char *commands[] = {
        "vkGetPhysicalDeviceExternalBufferPropertiesKHR",
        "vkGetPhysicalDeviceExternalFencePropertiesKHR",
        "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR"};
    const char *core_commands[] = {
        "vkGetPhysicalDeviceExternalBufferProperties",
        "vkGetPhysicalDeviceExternalFenceProperties",
        "vkGetPhysicalDeviceExternalSemaphoreProperties"};
    for (uint32_t i = 0; i < 3; ++i)
        assert(!gipa(instance, commands[i]) && !pdpa(instance, commands[i]));
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(nullptr, "vkCreateInstance"));
    assert(create_instance);
    VkInstance unrelated_instance{};
    VkInstanceCreateInfo unrelated_info{};
    unrelated_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    assert(create_instance(&unrelated_info, nullptr, &unrelated_instance) == VK_SUCCESS &&
        unrelated_instance);
    assert(enable_fixture(unrelated_instance, physical) == VK_ERROR_INITIALIZATION_FAILED);
    const auto destroy_unrelated = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(unrelated_instance, "vkDestroyInstance"));
    assert(destroy_unrelated);
    destroy_unrelated(unrelated_instance, nullptr);
    assert(enable_fixture(instance, physical) == VK_SUCCESS);
    for (uint32_t i = 0; i < 3; ++i) {
        const auto from_gipa = gipa(instance, commands[i]);
        assert(from_gipa && from_gipa == pdpa(instance, commands[i]));
        assert(!gipa(instance, core_commands[i]) && !pdpa(instance, core_commands[i]));
    }

    const VkExternalMemoryHandleTypeFlagBits memory_types[] = {
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT};
    const auto get_buffer = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalBufferPropertiesKHR>(
        gipa(instance, commands[0]));
    for (const auto handle_type : memory_types) {
        // Canary nodes intentionally exercise write bounds beyond valid-use
        // chains; this is fixture robustness evidence, not API conformance.
        VkBaseInStructure in_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        VkBaseOutStructure out_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        VkPhysicalDeviceExternalBufferInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
        info.pNext = &in_tail;
        info.handleType = handle_type;
        VkExternalBufferProperties out{};
        out.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
        out.pNext = &out_tail;
        out.externalMemoryProperties.externalMemoryFeatures = 0xffffffffu;
        out.externalMemoryProperties.exportFromImportedHandleTypes = 0xffffffffu;
        out.externalMemoryProperties.compatibleHandleTypes = 0;
        get_buffer(physical, &info, &out);
        assert(info.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO &&
            info.pNext == &in_tail && out.sType == VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES &&
            out.pNext == &out_tail && in_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO &&
            out_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
        assert(out.externalMemoryProperties.externalMemoryFeatures == 0 &&
            out.externalMemoryProperties.exportFromImportedHandleTypes == 0 &&
            out.externalMemoryProperties.compatibleHandleTypes ==
                static_cast<VkExternalMemoryHandleTypeFlags>(handle_type));
    }

    const VkExternalFenceHandleTypeFlagBits fence_types[] = {
        VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
        VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT};
    const auto get_fence = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalFencePropertiesKHR>(
        gipa(instance, commands[1]));
    for (const auto handle_type : fence_types) {
        VkBaseInStructure in_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        VkBaseOutStructure out_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        VkPhysicalDeviceExternalFenceInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO;
        info.pNext = &in_tail;
        info.handleType = handle_type;
        VkExternalFenceProperties out{};
        out.sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES;
        out.pNext = &out_tail;
        out.exportFromImportedHandleTypes = 0xffffffffu;
        out.compatibleHandleTypes = 0xffffffffu;
        out.externalFenceFeatures = 0xffffffffu;
        get_fence(physical, &info, &out);
        assert(info.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO &&
            info.pNext == &in_tail && out.sType == VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES &&
            out.pNext == &out_tail && in_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO &&
            out_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
        assert(!out.exportFromImportedHandleTypes && !out.compatibleHandleTypes &&
            !out.externalFenceFeatures);
    }

    const VkExternalSemaphoreHandleTypeFlagBits semaphore_types[] = {
        VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
        VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
        VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT};
    const auto get_semaphore = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR>(
        gipa(instance, commands[2]));
    for (const auto handle_type : semaphore_types) {
        VkBaseInStructure in_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        VkBaseOutStructure out_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        VkPhysicalDeviceExternalSemaphoreInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO;
        info.pNext = &in_tail;
        info.handleType = handle_type;
        VkExternalSemaphoreProperties out{};
        out.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES;
        out.pNext = &out_tail;
        out.exportFromImportedHandleTypes = 0xffffffffu;
        out.compatibleHandleTypes = 0xffffffffu;
        out.externalSemaphoreFeatures = 0xffffffffu;
        get_semaphore(physical, &info, &out);
        assert(info.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO &&
            info.pNext == &in_tail && out.sType == VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES &&
            out.pNext == &out_tail && in_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO &&
            out_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
        assert(!out.exportFromImportedHandleTypes && !out.compatibleHandleTypes &&
            !out.externalSemaphoreFeatures);
    }

    const auto get_image = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2KHR>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties2KHR"));
    assert(get_image);
    VkPhysicalDeviceImageFormatInfo2 image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.type = VK_IMAGE_TYPE_2D;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkBaseOutStructure ordinary_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
    VkImageFormatProperties2 image_out{};
    image_out.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    image_out.pNext = &ordinary_tail;
    assert(get_image(physical, &image_info, &image_out) == VK_SUCCESS);
    assert(image_out.sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 &&
        image_out.pNext == &ordinary_tail && ordinary_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO &&
        image_out.imageFormatProperties.maxExtent.width == osvgpu_wddm_max_buffer_bytes &&
        image_out.imageFormatProperties.maxExtent.height == osvgpu_wddm_max_buffer_bytes &&
        image_out.imageFormatProperties.maxMipLevels == 1 &&
        image_out.imageFormatProperties.sampleCounts == VK_SAMPLE_COUNT_1_BIT);

    VkBaseInStructure zero_input_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
    VkPhysicalDeviceExternalImageFormatInfo external_image_info{};
    external_image_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
    external_image_info.pNext = &zero_input_tail;
    external_image_info.handleType = static_cast<VkExternalMemoryHandleTypeFlagBits>(0);
    image_info.pNext = &external_image_info;
    VkBaseOutStructure zero_image_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
    VkExternalImageFormatProperties zero_external_out{};
    zero_external_out.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
    zero_external_out.pNext = &zero_image_tail;
    zero_external_out.externalMemoryProperties.externalMemoryFeatures = 0xffffffffu;
    zero_external_out.externalMemoryProperties.exportFromImportedHandleTypes = 0xffffffffu;
    zero_external_out.externalMemoryProperties.compatibleHandleTypes = 0x55u;
    image_out = {};
    image_out.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    image_out.pNext = &zero_external_out;
    assert(get_image(physical, &image_info, &image_out) == VK_SUCCESS);
    assert(image_info.pNext == &external_image_info && external_image_info.pNext == &zero_input_tail &&
        image_out.sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 &&
        image_out.pNext == &zero_external_out && zero_external_out.sType ==
            VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES &&
        zero_external_out.pNext == &zero_image_tail && zero_image_tail.sType ==
            VK_STRUCTURE_TYPE_APPLICATION_INFO &&
        image_out.imageFormatProperties.maxExtent.width == osvgpu_wddm_max_buffer_bytes);
    assert(zero_external_out.externalMemoryProperties.externalMemoryFeatures == 0xffffffffu &&
        zero_external_out.externalMemoryProperties.exportFromImportedHandleTypes == 0xffffffffu &&
        zero_external_out.externalMemoryProperties.compatibleHandleTypes == 0x55u);

    for (const auto handle_type : memory_types) {
        external_image_info.handleType = handle_type;
        image_out = {};
        image_out.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        image_out.pNext = &zero_external_out;
        image_out.imageFormatProperties.maxExtent = {9, 8, 7};
        zero_external_out.externalMemoryProperties.externalMemoryFeatures = 0xffffffffu;
        zero_external_out.externalMemoryProperties.exportFromImportedHandleTypes = 0xffffffffu;
        zero_external_out.externalMemoryProperties.compatibleHandleTypes = 0;
        assert(get_image(physical, &image_info, &image_out) == VK_ERROR_FORMAT_NOT_SUPPORTED);
        assert(image_info.pNext == &external_image_info && external_image_info.pNext == &zero_input_tail &&
            image_out.sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 &&
            image_out.pNext == &zero_external_out && zero_external_out.pNext == &zero_image_tail &&
            zero_external_out.sType == VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES &&
            zero_image_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO &&
            image_out.imageFormatProperties.maxExtent.width == 0 &&
            image_out.imageFormatProperties.maxExtent.height == 0 &&
            image_out.imageFormatProperties.maxExtent.depth == 0 &&
            image_out.imageFormatProperties.maxMipLevels == 0 &&
            image_out.imageFormatProperties.maxArrayLayers == 0 &&
            image_out.imageFormatProperties.sampleCounts == 0 &&
            image_out.imageFormatProperties.maxResourceSize == 0);
        assert(zero_external_out.externalMemoryProperties.externalMemoryFeatures == 0 &&
            zero_external_out.externalMemoryProperties.exportFromImportedHandleTypes == 0 &&
            zero_external_out.externalMemoryProperties.compatibleHandleTypes ==
                static_cast<VkExternalMemoryHandleTypeFlags>(handle_type));
    }

    // A format without support. (RGBA8 UNORM is a linear transfer format.)
    image_info.pNext = nullptr;
    image_info.format = VK_FORMAT_R8G8B8A8_SRGB;
    image_out = {};
    image_out.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    image_out.pNext = &ordinary_tail;
    assert(get_image(physical, &image_info, &image_out) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    assert(image_out.sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 &&
        image_out.pNext == &ordinary_tail && ordinary_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO &&
        image_out.imageFormatProperties.maxExtent.width == 0 &&
        image_out.imageFormatProperties.maxExtent.height == 0 &&
        image_out.imageFormatProperties.maxExtent.depth == 0 &&
        image_out.imageFormatProperties.maxMipLevels == 0 &&
        image_out.imageFormatProperties.maxArrayLayers == 0 &&
        image_out.imageFormatProperties.sampleCounts == 0 &&
        image_out.imageFormatProperties.maxResourceSize == 0);
    std::puts("PASS fixture-only external buffer/fence/semaphore dispatch: valid handle types, conservative masks, output fields and pNext preservation");
    std::puts("PASS fixture-only external image-format query: ordinary/zero-handle support, unsupported external masks, invalid format and chain preservation");
}

struct discovery_thread_args {
    VkInstance instance;
    PFN_vkEnumeratePhysicalDevices enumerate;
    PFN_vkEnumeratePhysicalDeviceGroupsKHR groups;
    enumerate_luid_fn enumerate_luid;
    LONG failed;
    VkPhysicalDevice handles[2];
};

static DWORD WINAPI enumerate_generic_thread(void *context)
{
    auto *args = static_cast<discovery_thread_args *>(context);
    discovery_checkpoint("worker generic entered");
    for (unsigned iteration = 0; iteration < 16; ++iteration) {
        uint32_t count = 0;
        const VkResult status = args->enumerate(args->instance, &count, nullptr);
        if (status != VK_SUCCESS || count != 2) {
            std::fprintf(stderr, "DISCOVERY GENERIC FAILURE: status=%d count=%u\n", status, count);
            std::fflush(stderr);
            InterlockedExchange(&args->failed, 1);
            return 0;
        }
        count = 2;
        VkPhysicalDevice devices[2]{};
        if (args->enumerate(args->instance, &count, devices) != VK_SUCCESS || count != 2 ||
            (args->handles[0] && args->handles[0] != devices[0]) ||
            (args->handles[1] && args->handles[1] != devices[1])) {
            InterlockedExchange(&args->failed, 1);
            return 0;
        }
        args->handles[0] = devices[0];
        args->handles[1] = devices[1];
    }
    return 0;
}

static DWORD WINAPI enumerate_groups_thread(void *context)
{
    auto *args = static_cast<discovery_thread_args *>(context);
    discovery_checkpoint("worker groups entered");
    for (unsigned iteration = 0; iteration < 16; ++iteration) {
        uint32_t count = 0;
        const VkResult status = args->groups(args->instance, &count, nullptr);
        if (status != VK_SUCCESS || count != 2) {
            std::fprintf(stderr, "DISCOVERY GROUP FAILURE: status=%d count=%u\n", status, count);
            std::fflush(stderr);
            InterlockedExchange(&args->failed, 1);
            return 0;
        }
        VkPhysicalDeviceGroupProperties groups[2]{};
        for (auto &group : groups)
            group.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
        count = 2;
        if (args->groups(args->instance, &count, groups) != VK_SUCCESS || count != 2 ||
            groups[0].physicalDeviceCount != 1 || groups[1].physicalDeviceCount != 1 ||
            (args->handles[0] && args->handles[0] != groups[0].physicalDevices[0]) ||
            (args->handles[1] && args->handles[1] != groups[1].physicalDevices[0])) {
            InterlockedExchange(&args->failed, 1);
            return 0;
        }
        args->handles[0] = groups[0].physicalDevices[0];
        args->handles[1] = groups[1].physicalDevices[0];
    }
    return 0;
}

static DWORD WINAPI enumerate_luid_thread(void *context)
{
    auto *args = static_cast<discovery_thread_args *>(context);
    discovery_checkpoint("worker LUID entered");
    for (unsigned iteration = 0; iteration < 16; ++iteration) {
        uint32_t count = 0;
        const VkResult status = args->enumerate_luid(args->instance, second_luid, &count, nullptr);
        if (status != VK_SUCCESS || count != 1) {
            std::fprintf(stderr, "DISCOVERY LUID FAILURE: status=%d count=%u\n", status, count);
            std::fflush(stderr);
            InterlockedExchange(&args->failed, 1);
            return 0;
        }
        count = 1;
        VkPhysicalDevice device{};
        if (args->enumerate_luid(args->instance, second_luid, &count, &device) != VK_SUCCESS ||
            count != 1 || !device || (args->handles[0] && args->handles[0] != device)) {
            InterlockedExchange(&args->failed, 1);
            return 0;
        }
        args->handles[0] = device;
    }
    return 0;
}

struct discovery_allocator_state { UINT allocations, frees, fail_at; };

static void *VKAPI_CALL discovery_allocate(void *context, size_t bytes, size_t alignment,
    VkSystemAllocationScope)
{
    (void)alignment;
    auto *state = static_cast<discovery_allocator_state *>(context);
    if (++state->allocations == state->fail_at) return nullptr;
    return std::malloc(bytes);
}

static void *VKAPI_CALL discovery_reallocate(void *context, void *original, size_t bytes,
    size_t alignment, VkSystemAllocationScope)
{
    (void)context; (void)alignment;
    return std::realloc(original, bytes);
}

static void VKAPI_CALL discovery_free(void *context, void *memory)
{
    ++static_cast<discovery_allocator_state *>(context)->frees;
    std::free(memory);
}

bool fixture_wddm_pin_module()
{
    ++module_pin_attempts;
    return !fail_module_pin;
}

static void test_free_command_arrays(PFN_vkGetDeviceProcAddr gdpa,
    PFN_vkCreateDevice create_device_api, PFN_vkDestroyDevice destroy_device_api,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &info)
{
    trace.clear();
    VkDevice device{};
    assert(create_device_api(physical,&info,nullptr,&device)==VK_SUCCESS);
    const auto create_pool=reinterpret_cast<PFN_vkCreateCommandPool>(gdpa(device,"vkCreateCommandPool"));
    const auto destroy_pool=reinterpret_cast<PFN_vkDestroyCommandPool>(gdpa(device,"vkDestroyCommandPool"));
    const auto allocate=reinterpret_cast<PFN_vkAllocateCommandBuffers>(gdpa(device,"vkAllocateCommandBuffers"));
    const auto release=reinterpret_cast<PFN_vkFreeCommandBuffers>(gdpa(device,"vkFreeCommandBuffers"));
    const auto begin=reinterpret_cast<PFN_vkBeginCommandBuffer>(gdpa(device,"vkBeginCommandBuffer"));
    const auto copy=reinterpret_cast<PFN_vkCmdCopyBuffer>(gdpa(device,"vkCmdCopyBuffer"));
    const auto end=reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(device,"vkEndCommandBuffer"));
    assert(create_pool&&destroy_pool&&allocate&&release&&begin&&copy&&end);
    auto *source=static_cast<unsigned char *>(VirtualAlloc(nullptr,osvgpu_probe_buffer_bytes,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    auto *destination=static_cast<unsigned char *>(VirtualAlloc(nullptr,osvgpu_probe_buffer_bytes,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    assert(source&&destination);std::memset(source,0x35,osvgpu_probe_buffer_bytes);std::memset(destination,0xca,osvgpu_probe_buffer_bytes);
    VkBuffer buffers[2]{};
    assert(osvgpu_vulkan_fixture_attach_buffers(device,source,destination,&buffers[0],&buffers[1])==STATUS_SUCCESS);
    VkCommandPoolCreateInfo pi{};pi.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool{};assert(create_pool(device,&pi,nullptr,&pool)==VK_SUCCESS);
    VkCommandBufferAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool=pool;ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ai.commandBufferCount=1;
    VkCommandBufferBeginInfo bi{};bi.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    const auto before=trace;
    for(unsigned position=0;position<3;++position) {
        VkCommandBuffer command{};assert(allocate(device,&ai,&command)==VK_SUCCESS&&valid_loader_magic_value(command));
        assert(begin(command,&bi)==VK_SUCCESS);const VkBufferCopy region{3,7,11};copy(command,buffers[0],buffers[1],1,&region);
        const VkCommandBuffer all_null[3]{};release(device,pool,3,all_null);
        assert(end(command)==VK_SUCCESS); // null entries must preserve recording
        VkCommandBuffer mixed[3]{};mixed[position]=command;release(device,pool,3,mixed);
        VkCommandBuffer replacement{};
        assert(allocate(device,&ai,&replacement)==VK_SUCCESS&&valid_loader_magic_value(replacement));
        assert(begin(replacement,&bi)==VK_SUCCESS);copy(replacement,buffers[0],buffers[1],1,&region);
        assert(end(replacement)==VK_SUCCESS); // stale copy/error state was discarded
        release(device,pool,1,&replacement);
    }
    assert(trace==before); // freeing host recordings never submits GPU work
    for(UINT i=0;i<osvgpu_probe_buffer_bytes;++i)assert(source[i]==0x35&&destination[i]==0xca);
    destroy_pool(device,pool,nullptr);destroy_device_api(device,nullptr);
    check_backing(0,MEM_FREE);check_backing(1,MEM_FREE);
    std::puts("PASS FreeCommandBuffers null arrays, valid handle in each position, recording preservation and fresh allocation without backend work");
}

struct memory_lifecycle_shared {
    HANDLE start;
    HANDLE allocations_ready;
    HANDLE release_allocations;
    volatile LONG workers_ready;
    volatile LONG failures;
    LONG worker_count;
};
struct memory_lifecycle_worker {
    memory_lifecycle_shared *shared;
    PFN_vkAllocateMemory allocate_memory;
    PFN_vkFreeMemory free_memory;
    VkDevice device;
    uint32_t allocated_count;
    VkDeviceMemory memories[64];
};
static DWORD WINAPI memory_lifecycle_worker_thread(void *context)
{
    auto *args = static_cast<memory_lifecycle_worker *>(context);
    if (WaitForSingleObject(args->shared->start, 30000) != WAIT_OBJECT_0) {
        InterlockedIncrement(&args->shared->failures);
    } else {
        VkMemoryAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        info.allocationSize = 4096;
        for (uint32_t i = 0; i < 64; ++i) {
            if (args->allocate_memory(args->device, &info, nullptr,
                    &args->memories[i]) != VK_SUCCESS || !args->memories[i]) {
                InterlockedIncrement(&args->shared->failures);
                break;
            }
            ++args->allocated_count;
        }
    }
    if (InterlockedIncrement(&args->shared->workers_ready) ==
        args->shared->worker_count)
        SetEvent(args->shared->allocations_ready);
    if (WaitForSingleObject(args->shared->release_allocations, 30000) != WAIT_OBJECT_0)
        InterlockedIncrement(&args->shared->failures);
    for (uint32_t i = 0; i < args->allocated_count; ++i)
        args->free_memory(args->device, args->memories[i], nullptr);
    return 0;
}
static void test_concurrent_memory_lifecycle(VkDevice device,
    PFN_vkAllocateMemory allocate_memory, PFN_vkFreeMemory free_memory)
{
    constexpr LONG worker_count = 8;
    memory_lifecycle_shared shared{};
    shared.worker_count = worker_count;
    shared.start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    shared.allocations_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    shared.release_allocations = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(shared.start && shared.allocations_ready && shared.release_allocations);
    memory_lifecycle_worker args[worker_count]{};
    HANDLE workers[worker_count]{};
    for (LONG i = 0; i < worker_count; ++i) {
        args[i].shared = &shared;
        args[i].allocate_memory = allocate_memory;
        args[i].free_memory = free_memory;
        args[i].device = device;
        workers[i] = CreateThread(nullptr, 0, memory_lifecycle_worker_thread,
            &args[i], 0, nullptr);
        assert(workers[i]);
    }
    assert(SetEvent(shared.start));
    assert(WaitForSingleObject(shared.allocations_ready, 30000) == WAIT_OBJECT_0);
    assert(InterlockedCompareExchange(&shared.failures, 0, 0) == 0);
    for (const auto &worker : args) assert(worker.allocated_count == 64);
    assert(SetEvent(shared.release_allocations));
    assert(WaitForMultipleObjects(worker_count, workers, TRUE, 30000) == WAIT_OBJECT_0);
    assert(InterlockedCompareExchange(&shared.failures, 0, 0) == 0);
    for (HANDLE worker : workers) CloseHandle(worker);
    CloseHandle(shared.start);
    CloseHandle(shared.allocations_ready);
    CloseHandle(shared.release_allocations);
    std::puts("PASS same-device concurrent memory lifecycle: 8 workers hold 512 distinct allocations, then free concurrently");
}

static void test_graphics_buffer_binding(PFN_vkGetDeviceProcAddr gdpa,
    PFN_vkCreateDevice create_device_api, PFN_vkDestroyDevice destroy_device_api,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    extra_graphics_features = OSVGPU_UMD_FEATURE_SPIRV_SUBMIT |
        OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    extra_graphics_features2 = 0x1cu;
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS);
    extra_graphics_features = extra_graphics_features2 = 0;
    const auto create = reinterpret_cast<PFN_vkCreateBuffer>(gdpa(device, "vkCreateBuffer"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyBuffer>(gdpa(device, "vkDestroyBuffer"));
    const auto allocate = reinterpret_cast<PFN_vkAllocateMemory>(gdpa(device, "vkAllocateMemory"));
    const auto free = reinterpret_cast<PFN_vkFreeMemory>(gdpa(device, "vkFreeMemory"));
    const auto bind = reinterpret_cast<PFN_vkBindBufferMemory>(gdpa(device, "vkBindBufferMemory"));
    assert(create && destroy && allocate && free && bind);
    VkBuffer buffer{};
    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = 112;
    buffer_info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    assert(create(device, &buffer_info, nullptr, &buffer) == VK_SUCCESS);
    VkDeviceMemory memory{};
    VkMemoryAllocateInfo memory_info{};
    memory_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    memory_info.allocationSize = 4096;
    assert(allocate(device, &memory_info, nullptr, &memory) == VK_SUCCESS);
    api_resource_count = 0;
    buffer_api_mode = true;
    expected_graphics_buffer_width = static_cast<UINT>(buffer_info.size);
    assert(bind(device, buffer, memory, 0) == VK_SUCCESS && api_resource_count == 1);
    expected_graphics_buffer_width = 0;
    destroy(device, buffer, nullptr);
    free(device, memory, nullptr);
    assert(!api_resources[0].live);
    buffer_api_mode = false;
    destroy_device_api(device, nullptr);
    puts("PASS combined graphics buffer bind sends logical width 112 with 4096-byte pitch and backing");
}

// A structure no registry defines, standing for one that an enabled layer adds
// to a create info for its own use.
struct layer_private_create_info {
    VkStructureType sType;
    const void *pNext;
    uint64_t payload;
};
static constexpr VkStructureType layer_private_stype =
    static_cast<VkStructureType>(0x7ffff001);

static void test_buffer_view_create_chain(VkDevice device,
    VkBufferViewCreateInfo info, PFN_vkCreateBufferView create,
    PFN_vkDestroyBufferView destroy)
{
    device_allocator_state state{};
    state.lock_probe_device = device;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = device_allocate;
    allocator.pfnReallocation = device_reallocate;
    allocator.pfnFree = device_free;

    // An acyclic chain of structures the device does not support is skipped:
    // one private to a layer, then one from Vulkan 1.4.
    VkBufferUsageFlags2CreateInfo usage2{};
    usage2.sType = VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO;
    usage2.usage = VK_BUFFER_USAGE_2_STORAGE_TEXEL_BUFFER_BIT;
    layer_private_create_info layer{layer_private_stype, &usage2, 0x5a5a5a5a5a5a5a5aull};
    info.pNext = &layer;
    VkBufferView view{};
    assert(create(device, &info, &allocator, &view) == VK_SUCCESS && view);
    assert(state.allocated == 1 && state.freed == 0);
    destroy(device, view, &allocator);
    assert(state.allocated == 1 && state.freed == 1 &&
        state.callbacks_under_device_lock == 0);
    assert(layer.sType == layer_private_stype && layer.pNext == &usage2 &&
        layer.payload == 0x5a5a5a5a5a5a5a5aull && !usage2.pNext);

    // A looping chain is refused before anything is allocated, including a
    // loop that does not return to the first node.
    layer_private_create_info loop_tail{layer_private_stype, nullptr, 0};
    layer_private_create_info loop_head{layer_private_stype, &loop_tail, 0};
    loop_tail.pNext = &loop_head;
    layer.pNext = &loop_head;
    view = reinterpret_cast<VkBufferView>(static_cast<uintptr_t>(1));
    assert(create(device, &info, &allocator, &view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !view);
    layer.pNext = &layer;
    assert(create(device, &info, &allocator, &view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !view);
    assert(state.allocated == 1 && state.freed == 1);
    std::puts("PASS Vulkan buffer view pNext: unsupported structures skipped, loops refused, allocator balanced");
}

// A debug name cannot extend a buffer view, so the ICD skips it there: alone,
// and on either side of a structure it does not know.
static void test_buffer_view_debug_name_chain(VkDevice device,
    VkBufferViewCreateInfo info, PFN_vkCreateBufferView create,
    PFN_vkDestroyBufferView destroy)
{
    device_allocator_state state{};
    state.lock_probe_device = device;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = device_allocate;
    allocator.pfnReallocation = device_reallocate;
    allocator.pfnFree = device_free;
    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        nullptr, VK_OBJECT_TYPE_UNKNOWN, 1, "buffer view"};
    layer_private_create_info layer{layer_private_stype, nullptr, 0};
    const auto accept = [&](const void *chain) {
        info.pNext = chain;
        const unsigned allocated = state.allocated;
        VkBufferView view{};
        assert(create(device, &info, &allocator, &view) == VK_SUCCESS && view);
        destroy(device, view, &allocator);
        assert(state.allocated == allocated + 1 && state.freed == state.allocated);
    };
    accept(&name);
    name.pNext = &layer;
    accept(&name);
    name.pNext = nullptr;
    layer.pNext = &name;
    accept(&layer);
    std::puts("PASS Vulkan buffer view pNext: debug name skipped, alone and beside an unknown structure");
}

static void test_public_buffer_memory(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api, VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto get_memory_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
    assert(get_properties && get_memory_properties);
    VkPhysicalDeviceProperties properties{};
    get_properties(physical, &properties);
    assert(properties.limits.minMemoryMapAlignment == 64 &&
        properties.limits.maxMemoryAllocationCount == 4096);
    VkPhysicalDeviceMemoryProperties memory_properties{};
    get_memory_properties(physical, &memory_properties);
    assert(memory_properties.memoryHeapCount == 1 && memory_properties.memoryHeaps[0].size ==
        (1ull << 30) && memory_properties.memoryHeaps[0].flags == VK_MEMORY_HEAP_DEVICE_LOCAL_BIT &&
        memory_properties.memoryTypeCount == 1 &&
        memory_properties.memoryTypes[0].heapIndex == 0 &&
        memory_properties.memoryTypes[0].propertyFlags ==
            (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));

    trace.clear();
    api_resource_count = 0;
    api_expected_copy_count = api_expected_copy_index = 0;
    buffer_api_mode = true;
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS &&
        device && trace == "AQDC");

    const auto create_buffer = reinterpret_cast<PFN_vkCreateBuffer>(gdpa(device, "vkCreateBuffer"));
    const auto destroy_buffer = reinterpret_cast<PFN_vkDestroyBuffer>(gdpa(device, "vkDestroyBuffer"));
    const auto create_buffer_view = osvgpu_vulkan_fixture_create_buffer_view;
    const auto destroy_buffer_view = osvgpu_vulkan_fixture_destroy_buffer_view;
    const auto get_format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
    const auto get_requirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
        gdpa(device, "vkGetBufferMemoryRequirements"));
#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
    const auto get_device_buffer_requirements = reinterpret_cast<PFN_vkGetDeviceBufferMemoryRequirements>(
        gdpa(device, "vkGetDeviceBufferMemoryRequirements"));
    const auto get_device_buffer_requirements_khr = reinterpret_cast<PFN_vkGetDeviceBufferMemoryRequirementsKHR>(
        gdpa(device, "vkGetDeviceBufferMemoryRequirementsKHR"));
#endif
    const auto allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(gdpa(device, "vkAllocateMemory"));
    const auto free_memory = reinterpret_cast<PFN_vkFreeMemory>(gdpa(device, "vkFreeMemory"));
    const auto bind_memory = reinterpret_cast<PFN_vkBindBufferMemory>(gdpa(device, "vkBindBufferMemory"));
    const auto get_req2 = reinterpret_cast<PFN_vkGetBufferMemoryRequirements2KHR>(gdpa(device, "vkGetBufferMemoryRequirements2KHR"));
    const auto bind2 = reinterpret_cast<PFN_vkBindBufferMemory2KHR>(gdpa(device, "vkBindBufferMemory2KHR"));
    assert(get_req2 && bind2 && !gdpa(device, "vkGetBufferMemoryRequirements2") &&
        !gdpa(device, "vkBindBufferMemory2"));
    const auto map_memory = reinterpret_cast<PFN_vkMapMemory>(gdpa(device, "vkMapMemory"));
    const auto unmap_memory = reinterpret_cast<PFN_vkUnmapMemory>(gdpa(device, "vkUnmapMemory"));
    const auto flush = reinterpret_cast<PFN_vkFlushMappedMemoryRanges>(
        gdpa(device, "vkFlushMappedMemoryRanges"));
    const auto invalidate = reinterpret_cast<PFN_vkInvalidateMappedMemoryRanges>(
        gdpa(device, "vkInvalidateMappedMemoryRanges"));
    // Core 1.0: resolves on every device. Recording is refused without a
    // graphics queue (tests/test_vulkan_transfer2.cpp).
    assert(gipa(instance, "vkCmdClearColorImage") && gdpa(device, "vkCmdClearColorImage"));
    assert(!gdpa(device, "vkGetBufferDeviceAddress") &&
        !gdpa(device, "vkGetBufferDeviceAddressKHR") &&
        !gdpa(device, "vkGetBufferDeviceAddressEXT") &&
        !gipa(instance, "vkGetBufferDeviceAddress") &&
        !gipa(instance, "vkGetBufferDeviceAddressKHR") &&
        !gipa(instance, "vkGetBufferDeviceAddressEXT"));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(device, "vkGetDeviceQueue"));
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(device, "vkCreateCommandPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(
        gdpa(device, "vkDestroyCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(device, "vkAllocateCommandBuffers"));
    const auto release_commands = reinterpret_cast<PFN_vkFreeCommandBuffers>(
        gdpa(device, "vkFreeCommandBuffers"));
    const auto begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(gdpa(device, "vkBeginCommandBuffer"));
    const auto reset_buffer = reinterpret_cast<PFN_vkResetCommandBuffer>(
        gdpa(device, "vkResetCommandBuffer"));
    const auto copy = reinterpret_cast<PFN_vkCmdCopyBuffer>(gdpa(device, "vkCmdCopyBuffer"));
    const auto copy2 = osvgpu_vulkan_fixture_cmd_copy_buffer2;
    const auto copy2_khr = osvgpu_vulkan_fixture_cmd_copy_buffer2_khr;
    const auto update = reinterpret_cast<PFN_vkCmdUpdateBuffer>(gdpa(device, "vkCmdUpdateBuffer"));
    const auto fill = reinterpret_cast<PFN_vkCmdFillBuffer>(gdpa(device, "vkCmdFillBuffer"));
    const auto pipeline_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(
        gdpa(device, "vkCmdPipelineBarrier"));
    const auto execute_commands = reinterpret_cast<PFN_vkCmdExecuteCommands>(
        gdpa(device, "vkCmdExecuteCommands"));
    const auto trim_pool = reinterpret_cast<PFN_vkTrimCommandPoolKHR>(
        gdpa(device, "vkTrimCommandPoolKHR"));
    const auto end = reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(device, "vkEndCommandBuffer"));
    const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(gdpa(device, "vkQueueSubmit"));
    const auto create_fence = reinterpret_cast<PFN_vkCreateFence>(gdpa(device, "vkCreateFence"));
    const auto destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(gdpa(device, "vkDestroyFence"));
    const auto get_fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(gdpa(device, "vkGetFenceStatus"));
    const auto reset_fences = reinterpret_cast<PFN_vkResetFences>(gdpa(device, "vkResetFences"));
    const auto wait_for_fences = reinterpret_cast<PFN_vkWaitForFences>(gdpa(device, "vkWaitForFences"));
    const auto create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(gdpa(device, "vkCreateSemaphore"));
    const auto destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(gdpa(device, "vkDestroySemaphore"));
    assert(create_buffer && destroy_buffer && get_format_properties && get_requirements && allocate_memory && free_memory &&
        bind_memory && map_memory && unmap_memory && flush && invalidate && get_queue &&
        create_pool && destroy_pool && allocate_commands && release_commands && begin && reset_buffer && copy &&
        update && fill && pipeline_barrier && execute_commands && trim_pool && end && submit &&
        create_fence && destroy_fence && get_fence_status && reset_fences && wait_for_fences &&
        create_semaphore && destroy_semaphore && copy2 && copy2_khr &&
        !gdpa(device, "vkCmdCopyBuffer2") && !gdpa(device, "vkCmdCopyBuffer2KHR") &&
        !gipa(instance, "vkCmdCopyBuffer2") && gipa(instance, "vkCmdCopyBuffer2KHR"));
    test_concurrent_memory_lifecycle(device, allocate_memory, free_memory);
    const char *device_commands[] = {"vkCreateBuffer", "vkDestroyBuffer",
        "vkGetBufferMemoryRequirements", "vkAllocateMemory", "vkFreeMemory",
        "vkBindBufferMemory", "vkMapMemory", "vkUnmapMemory",
        "vkFlushMappedMemoryRanges", "vkInvalidateMappedMemoryRanges", "vkCreateFence",
        "vkDestroyFence", "vkGetFenceStatus", "vkResetFences", "vkWaitForFences",
        "vkCreateSemaphore", "vkDestroySemaphore", "vkCmdCopyBuffer",
        "vkCmdUpdateBuffer", "vkCmdFillBuffer", "vkCmdPipelineBarrier",
        "vkCmdExecuteCommands",
        "vkTrimCommandPoolKHR"};
    for (const char *name : device_commands)
        assert(gipa(instance, name) == gdpa(device, name));

    VkFormatProperties texel_format_properties{};
    get_format_properties(physical, VK_FORMAT_R8_UNORM, &texel_format_properties);
    assert(!texel_format_properties.bufferFeatures);
    // Core 1.0 commands resolve even though no format offers texel buffers.
    assert(gdpa(device, "vkCreateBufferView") && gdpa(device, "vkDestroyBufferView") &&
        gipa(instance, "vkCreateBufferView") == gdpa(device, "vkCreateBufferView") &&
        gipa(instance, "vkDestroyBufferView") == gdpa(device, "vkDestroyBufferView"));

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = 70003;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer source{}, destination{};
    assert(create_buffer(device, &buffer_info, nullptr, &source) == VK_SUCCESS && source);
    assert(create_buffer(device, &buffer_info, nullptr, &destination) == VK_SUCCESS && destination);
    // Exercise the backing that a compute storage descriptor will reference.
    VkBufferCreateInfo storage_info = buffer_info;
    storage_info.size = 64;
    storage_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer storage_buffer{};
    assert(create_buffer(device, &storage_info, nullptr, &storage_buffer) == VK_SUCCESS &&
        storage_buffer);
    VkMemoryRequirements storage_requirements{};
    get_requirements(device, storage_buffer, &storage_requirements);
    assert(storage_requirements.size == 4096 && storage_requirements.alignment == 4096 &&
        storage_requirements.memoryTypeBits == 1);
    VkMemoryAllocateInfo storage_allocation{};
    storage_allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    storage_allocation.allocationSize = 2 * storage_requirements.size;
    VkDeviceMemory storage_memory{};
    assert(allocate_memory(device, &storage_allocation, nullptr, &storage_memory) == VK_SUCCESS);
    const UINT storage_index = api_resource_count;
    assert(bind_memory(device, storage_buffer, storage_memory, storage_requirements.alignment) ==
        VK_SUCCESS);
    assert(api_resource_count == storage_index + 1 && api_resources[storage_index].live);
    void *storage_mapping = nullptr;
    assert(map_memory(device, storage_memory, 0, VK_WHOLE_SIZE, 0, &storage_mapping) == VK_SUCCESS);
    assert(api_resources[storage_index].backing ==
        static_cast<unsigned char *>(storage_mapping) + storage_requirements.alignment);
    assert(api_resources[storage_index].bytes == storage_requirements.size);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, storage_buffer) ==
        api_resources[storage_index].gpu_virtual_address);
    assert(api_resources[storage_index].gpu_virtual_address != 0);
    unmap_memory(device, storage_memory);
    destroy_buffer(device, storage_buffer, nullptr);
    assert(!api_resources[storage_index].live);
    free_memory(device, storage_memory, nullptr);
    std::puts("PASS storage-buffer creation, nonzero-offset WDDM backing, mapping and teardown");

    VkBufferCreateInfo texel_info = buffer_info;
    texel_info.size = 4096;
    texel_info.usage = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    VkBufferCreateInfo unsupported = texel_info;
    VkBuffer rejected{};
    VkBuffer texel_buffer{};
    assert(create_buffer(device, &texel_info, nullptr, &texel_buffer) == VK_SUCCESS && texel_buffer);
    unsupported = texel_info;
    unsupported.usage |= VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
    assert(create_buffer(device, &unsupported, nullptr, &rejected) == VK_ERROR_FEATURE_NOT_PRESENT && !rejected);
    unsupported = buffer_info;
    unsupported.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    assert(create_buffer(device, &unsupported, nullptr, &rejected) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !rejected);
    VkMemoryRequirements texel_requirements{};
    get_requirements(device, texel_buffer, &texel_requirements);
    VkMemoryAllocateInfo texel_allocation{};
    texel_allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    texel_allocation.allocationSize = texel_requirements.size;
    texel_allocation.memoryTypeIndex = 0;
    VkDeviceMemory texel_memory{};
    assert(allocate_memory(device, &texel_allocation, nullptr, &texel_memory) == VK_SUCCESS && texel_memory);
    assert(bind_memory(device, texel_buffer, texel_memory, 0) == VK_SUCCESS);
    VkBufferViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
    view_info.buffer = texel_buffer;
    view_info.format = VK_FORMAT_R8_UNORM;
    view_info.offset = 16;
    view_info.range = 3;
    VkBufferView view_a{}, view_b{};
    device_allocator_state view_allocator_state{};
    VkAllocationCallbacks view_allocator{};
    view_allocator.pUserData = &view_allocator_state;
    view_allocator.pfnAllocation = device_allocate;
    view_allocator.pfnReallocation = device_reallocate;
    view_allocator.pfnFree = device_free;
    view_allocator_state.lock_probe_device = device;
    assert(create_buffer_view(device, &view_info, &view_allocator, &view_a) == VK_SUCCESS && view_a);
    view_info.offset = 1024;
    view_info.range = VK_WHOLE_SIZE;
    assert(create_buffer_view(device, &view_info, &view_allocator, &view_b) == VK_SUCCESS && view_b && view_a != view_b);
    assert(api_resources[api_resource_count - 1].live);
    view_info.offset = 2;
    VkBufferView invalid_view{};
    assert(create_buffer_view(device, &view_info, nullptr, &invalid_view) == VK_ERROR_FEATURE_NOT_PRESENT && !invalid_view);
    view_info.offset = 16;
    view_info.range = 0;
    assert(create_buffer_view(device, &view_info, nullptr, &invalid_view) == VK_ERROR_FEATURE_NOT_PRESENT && !invalid_view);
    view_info.range = 4096;
    view_info.offset = 8;
    assert(create_buffer_view(device, &view_info, nullptr, &invalid_view) == VK_ERROR_FEATURE_NOT_PRESENT && !invalid_view);
    view_info.range = 3;
    VkAllocationCallbacks incomplete_view_allocator = view_allocator;
    incomplete_view_allocator.pfnReallocation = nullptr;
    assert(create_buffer_view(device, &view_info, &incomplete_view_allocator, &invalid_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !invalid_view);
    destroy_buffer_view(device, view_a, nullptr);
    destroy_buffer_view(device, view_a, &incomplete_view_allocator);
    assert(view_allocator_state.freed == 0);
    destroy_buffer_view(device, view_a, &view_allocator);
    assert(view_allocator_state.allocated == 2 && view_allocator_state.freed == 1 &&
        view_allocator_state.callbacks_under_device_lock == 0);
    destroy_buffer_view(device, view_b, &view_allocator);
    assert(view_allocator_state.allocated == 2 && view_allocator_state.freed == 2 &&
        view_allocator_state.callbacks_under_device_lock == 0);
    test_buffer_view_create_chain(device, view_info, create_buffer_view,
        destroy_buffer_view);
    test_buffer_view_debug_name_chain(device, view_info, create_buffer_view,
        destroy_buffer_view);
    destroy_buffer(device, texel_buffer, nullptr);
    free_memory(device, texel_memory, nullptr);
    assert(api_resource_count && !api_resources[api_resource_count - 1].live);
    unsupported = buffer_info;
    unsupported.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    assert(create_buffer(device, &unsupported, nullptr, &rejected) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !rejected);
    unsupported = buffer_info;
    unsupported.size = 16ull * 1024 * 1024 + 1;
    assert(create_buffer(device, &unsupported, nullptr, &rejected) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY && !rejected);

    VkMemoryRequirements requirements{};
    get_requirements(device, source, &requirements);
    assert(requirements.size == 73728 && requirements.alignment == 4096 &&
        requirements.memoryTypeBits == 1);
#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
    assert(get_device_buffer_requirements && get_device_buffer_requirements_khr);
    VkDeviceBufferMemoryRequirements device_buffer_info{};
    device_buffer_info.sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS;
    device_buffer_info.pCreateInfo = &buffer_info;
    VkMemoryDedicatedRequirements dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
    VkMemoryRequirements2 queried{};
    queried.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    queried.pNext = &dedicated;
    get_device_buffer_requirements(device, &device_buffer_info, &queried);
    assert(queried.memoryRequirements.size == requirements.size &&
        queried.memoryRequirements.alignment == requirements.alignment &&
        queried.memoryRequirements.memoryTypeBits == requirements.memoryTypeBits &&
        !dedicated.prefersDedicatedAllocation && !dedicated.requiresDedicatedAllocation);
    VkMemoryRequirements2 queried_khr{};
    queried_khr.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    get_device_buffer_requirements_khr(device, &device_buffer_info, &queried_khr);
    assert(queried_khr.memoryRequirements.size == requirements.size &&
        queried_khr.memoryRequirements.alignment == requirements.alignment &&
        queried_khr.memoryRequirements.memoryTypeBits == requirements.memoryTypeBits);
    device_buffer_info.pCreateInfo = &texel_info;
    get_device_buffer_requirements(device, &device_buffer_info, &queried);
    get_device_buffer_requirements_khr(device, &device_buffer_info, &queried_khr);
    for (const auto &texel_query : {queried.memoryRequirements, queried_khr.memoryRequirements}) {
        assert(texel_query.size == texel_requirements.size &&
            texel_query.alignment == texel_requirements.alignment &&
            texel_query.memoryTypeBits == texel_requirements.memoryTypeBits);
    }
    device_buffer_info.pCreateInfo = &buffer_info;
    VkBaseInStructure invalid_query_tail{};
    invalid_query_tail.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    device_buffer_info.pNext = &invalid_query_tail;
    VkMemoryRequirements2 invalid_query{};
    invalid_query.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    invalid_query.memoryRequirements = {99, 99, 99};
    get_device_buffer_requirements(device, &device_buffer_info, &invalid_query);
    assert(!invalid_query.memoryRequirements.size && !invalid_query.memoryRequirements.alignment &&
        !invalid_query.memoryRequirements.memoryTypeBits);
    device_buffer_info.pNext = nullptr;
    device_buffer_info.pCreateInfo = &storage_info;
    VkMemoryRequirements2 storage_query{};
    storage_query.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    get_device_buffer_requirements(device, &device_buffer_info, &storage_query);
    assert(storage_query.memoryRequirements.size == storage_requirements.size &&
        storage_query.memoryRequirements.alignment == storage_requirements.alignment &&
        storage_query.memoryRequirements.memoryTypeBits == storage_requirements.memoryTypeBits);
    VkBufferCreateInfo rejected_buffer_info = buffer_info;
    rejected_buffer_info.usage = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    device_buffer_info.pCreateInfo = &rejected_buffer_info;
    invalid_query.memoryRequirements = {99, 99, 99};
    get_device_buffer_requirements(device, &device_buffer_info, &invalid_query);
    assert(!invalid_query.memoryRequirements.size);
    device_buffer_info.pCreateInfo = &buffer_info;
#endif
    VkMemoryRequirements2 requirements2{};
    requirements2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    requirements2.pNext = nullptr;
    VkBufferMemoryRequirementsInfo2 requirements_info{};
    requirements_info.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
    requirements_info.buffer = source;
    get_req2(device, &requirements_info, &requirements2);
    assert(requirements2.memoryRequirements.size == requirements.size &&
        requirements2.memoryRequirements.alignment == requirements.alignment &&
        requirements2.memoryRequirements.memoryTypeBits == requirements.memoryTypeBits);
    device_allocator_state callbacks_state{};
    VkAllocationCallbacks callbacks{};
    callbacks.pUserData = &callbacks_state;
    callbacks.pfnAllocation = device_allocate;
    callbacks.pfnFree = device_free;
    callbacks_state.lock_probe_device = device;
    VkMemoryAllocateInfo allocation_info{};
    allocation_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation_info.allocationSize = 1ull << 30;
    allocation_info.memoryTypeIndex = 0;
    VkMemoryAllocateFlagsInfo address_flags{};
    address_flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    address_flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    allocation_info.pNext = &address_flags;
    VkDeviceMemory address_memory{};
    assert(allocate_memory(device, &allocation_info, &callbacks, &address_memory) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !address_memory);
    allocation_info.pNext = nullptr;
    fail_device_allocation = true;
    VkDeviceMemory callback_failed_memory{};
    assert(allocate_memory(device, &allocation_info, &callbacks,
        &callback_failed_memory) == VK_ERROR_OUT_OF_HOST_MEMORY &&
        !callback_failed_memory);
    fail_device_allocation = false;
    VkDeviceMemory large_memory{};
    assert(allocate_memory(device, &allocation_info, &callbacks, &large_memory) ==
        VK_SUCCESS && large_memory);
    void *large_mapping = nullptr;
    assert(map_memory(device, large_memory, 0, VK_WHOLE_SIZE, 0, &large_mapping) ==
        VK_SUCCESS && large_mapping);
    auto *large_bytes = static_cast<volatile unsigned char *>(large_mapping);
    large_bytes[0] = 0x5a;
    large_bytes[(1ull << 30) - 1] = 0xa5;
    assert(large_bytes[0] == 0x5a && large_bytes[(1ull << 30) - 1] == 0xa5);
    unmap_memory(device, large_memory);
    VkMemoryAllocateInfo one_page_info{};
    one_page_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    one_page_info.allocationSize = 4096;
    one_page_info.memoryTypeIndex = 0;
    VkDeviceMemory small_while_full{};
    assert(allocate_memory(device, &one_page_info, nullptr, &small_while_full) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY && !small_while_full);
    VkDeviceMemory beyond_heap{};
    VkMemoryAllocateInfo too_large_info = allocation_info;
    too_large_info.allocationSize++;
    assert(allocate_memory(device, &too_large_info, &callbacks, &beyond_heap) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY && !beyond_heap);
    free_memory(device, large_memory, &callbacks);
    VkDeviceMemory rounding_page{};
    assert(allocate_memory(device, &one_page_info, nullptr, &rounding_page) ==
        VK_SUCCESS && rounding_page);
    VkMemoryAllocateInfo rounded_to_heap_info{};
    rounded_to_heap_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    rounded_to_heap_info.allocationSize = (1ull << 30) - 4095;
    rounded_to_heap_info.memoryTypeIndex = 0;
    VkDeviceMemory rounded_while_page_live{};
    assert(allocate_memory(device, &rounded_to_heap_info, nullptr,
        &rounded_while_page_live) == VK_ERROR_OUT_OF_DEVICE_MEMORY &&
        !rounded_while_page_live);
    free_memory(device, rounding_page, nullptr);
    VkDeviceMemory rounded_heap{};
    assert(allocate_memory(device, &rounded_to_heap_info, &callbacks, &rounded_heap) ==
        VK_SUCCESS && rounded_heap);
    void *rounded_mapping = nullptr;
    assert(map_memory(device, rounded_heap, 0, VK_WHOLE_SIZE, 0, &rounded_mapping) ==
        VK_SUCCESS && rounded_mapping);
    auto *rounded_bytes = static_cast<volatile unsigned char *>(rounded_mapping);
    rounded_bytes[rounded_to_heap_info.allocationSize - 1] = 0x3c;
    assert(rounded_bytes[rounded_to_heap_info.allocationSize - 1] == 0x3c);
    unmap_memory(device, rounded_heap);
    assert(allocate_memory(device, &one_page_info, nullptr, &small_while_full) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY && !small_while_full);
    free_memory(device, rounded_heap, &callbacks);
    VkDeviceMemory reused_memory{};
    assert(allocate_memory(device, &allocation_info, &callbacks, &reused_memory) ==
        VK_SUCCESS && reused_memory);
    free_memory(device, reused_memory, &callbacks);

    VkDeviceMemory *allocation_limit_handles = new VkDeviceMemory[4096]{};
    VkMemoryAllocateInfo minimum_allocation{};
    minimum_allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    minimum_allocation.allocationSize = 4096;
    minimum_allocation.memoryTypeIndex = 0;
    for (uint32_t i = 0; i < 4096; ++i)
        assert(allocate_memory(device, &minimum_allocation, nullptr,
            &allocation_limit_handles[i]) == VK_SUCCESS && allocation_limit_handles[i]);
    VkDeviceMemory beyond_count{};
    assert(allocate_memory(device, &minimum_allocation, nullptr, &beyond_count) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY && !beyond_count);
    free_memory(device, allocation_limit_handles[2048], nullptr);
    allocation_limit_handles[2048] = VK_NULL_HANDLE;
    assert(allocate_memory(device, &minimum_allocation, nullptr,
        &allocation_limit_handles[2048]) == VK_SUCCESS &&
        allocation_limit_handles[2048]);
    for (uint32_t i = 0; i < 4096; ++i)
        free_memory(device, allocation_limit_handles[i], nullptr);
    delete[] allocation_limit_handles;

    allocation_info = {};
    allocation_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation_info.allocationSize = requirements.size * 2;
    allocation_info.memoryTypeIndex = 0;
    VkDeviceMemory memory{};
    assert(allocate_memory(device, &allocation_info, &callbacks, &memory) == VK_SUCCESS && memory);
    VkMemoryAllocateInfo over_heap = allocation_info;
    over_heap.allocationSize = (1ull << 30) + 1;
    VkDeviceMemory rejected_memory{};
    assert(allocate_memory(device, &over_heap, &callbacks, &rejected_memory) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY && !rejected_memory);
    assert(bind_memory(device, source, memory, 1) == VK_ERROR_MEMORY_MAP_FAILED);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, source) == 0);
    VkBuffer partial{};
    assert(create_buffer(device, &buffer_info, &callbacks, &partial) == VK_SUCCESS && partial);
    partial_buffer_create = true;
    const UINT before_partial = api_resource_count;
    assert(bind_memory(device, partial, memory, 0) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    partial_buffer_create = false;
    assert(api_resource_count == before_partial + 1 && !api_resources[before_partial].live);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, partial) == 0);
    destroy_buffer(device, partial, &callbacks);
    VkBindBufferMemoryInfo bind_infos[2]{};
    for (auto &bind_info : bind_infos) bind_info.sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO;
    bind_infos[0].buffer = source; bind_infos[0].memory = memory;
    bind_infos[1].buffer = destination; bind_infos[1].memory = memory;
    bind_infos[1].memoryOffset = requirements.size;
    const UINT source_resource_index = api_resource_count;
    assert(bind2(device, 2, bind_infos) == VK_SUCCESS);
    assert(bind_memory(device, source, memory, 0) == VK_ERROR_MEMORY_MAP_FAILED);
    const uint64_t source_gpu_address = api_resources[source_resource_index].gpu_virtual_address;
    const uint64_t destination_gpu_address = api_resources[source_resource_index + 1].gpu_virtual_address;
    assert(source_gpu_address && destination_gpu_address && !(source_gpu_address & 4095u) &&
        !(destination_gpu_address & 4095u));
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, source) == source_gpu_address);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, destination) ==
        destination_gpu_address);
    osvgpu_vulkan_fixture_set_buffer_gpu_address(source, 0);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, source) == 0);
    osvgpu_vulkan_fixture_set_buffer_gpu_address(source, source_gpu_address);
    osvgpu_vulkan_fixture_set_buffer_gpu_address(source, 0x200001);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, source) == 0);
    osvgpu_vulkan_fixture_set_buffer_gpu_address(source, 0x200004);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, source) == 0);
    osvgpu_vulkan_fixture_set_buffer_gpu_address(source, source_gpu_address);
    constexpr uint64_t highest_page_aligned_address = UINT64_MAX & ~uint64_t{4095};
    assert(buffer_info.size > UINT64_MAX - highest_page_aligned_address);
    osvgpu_vulkan_fixture_set_buffer_gpu_address(destination, highest_page_aligned_address);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, destination) == 0);
    osvgpu_vulkan_fixture_set_buffer_gpu_address(destination, destination_gpu_address);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, source) == source_gpu_address);
    VkDevice other_device{};
    assert(create_device_api(physical, &device_info, nullptr, &other_device) == VK_SUCCESS &&
        other_device);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(other_device, destination) == 0);
    reinterpret_cast<PFN_vkDestroyDevice>(gdpa(other_device, "vkDestroyDevice"))(
        other_device, nullptr);

    void *bound_memory_base = nullptr;
    assert(map_memory(device, memory, 0, 1, 0, &bound_memory_base) == VK_SUCCESS &&
        bound_memory_base);
    assert(api_resources[source_resource_index].backing == bound_memory_base &&
        api_resources[source_resource_index + 1].backing ==
            static_cast<unsigned char *>(bound_memory_base) + requirements.size &&
        api_resources[source_resource_index].bytes == requirements.size &&
        api_resources[source_resource_index + 1].bytes == requirements.size);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, destination) ==
        destination_gpu_address);
    unmap_memory(device, memory);

    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = memory;
    range.offset = 37;
    range.size = 64;
    void *mapped = nullptr;
    assert(map_memory(device, memory, 37, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    assert((reinterpret_cast<uintptr_t>(mapped) - 37) % properties.limits.minMemoryMapAlignment == 0);
    void *double_map = nullptr;
    assert(map_memory(device, memory, 0, 1, 0, &double_map) == VK_ERROR_MEMORY_MAP_FAILED && !double_map);
    assert(flush(device, 1, &range) == VK_SUCCESS && invalidate(device, 1, &range) == VK_SUCCESS);
    range.offset = 0;
    range.size = 1;
    assert(flush(device, 1, &range) == VK_ERROR_MEMORY_MAP_FAILED);
    unmap_memory(device, memory);
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    auto *base = static_cast<unsigned char *>(mapped);
    for (size_t i = 0; i < 73728; ++i) base[i] = static_cast<unsigned char>((i * 37 + 11) & 0xff);
    std::memset(base + 73728, 0xcc, 73728);
    unmap_memory(device, memory);

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};
    device_allocator_state command_allocator_state{};
    VkAllocationCallbacks command_allocator{};
    command_allocator.pUserData = &command_allocator_state;
    command_allocator.pfnAllocation = device_allocate;
    command_allocator.pfnFree = device_free;
    assert(create_pool(device, &pool_info, &command_allocator, &pool) == VK_SUCCESS && pool);
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 2;
    VkCommandBuffer command_buffers[2]{};
    assert(allocate_commands(device, &command_info, command_buffers) == VK_SUCCESS &&
        command_buffers[0] && command_buffers[1]);
    VkCommandBuffer command = command_buffers[0];
    VkCommandBuffer second_command = command_buffers[1];
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    const VkBufferCopy overlapping{100, 102, 3};
    copy(command, source, source, 1, &overlapping);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    VkBufferCopy2 regions2[] = {
        {VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, 32, 64, 5},
        {VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, 128, 256, 7},
    };
    VkCopyBufferInfo2 copy_info2{};
    copy_info2.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2;
    copy_info2.srcBuffer = source;
    copy_info2.dstBuffer = destination;
    copy_info2.regionCount = 2;
    copy_info2.pRegions = regions2;
    copy2(command, &copy_info2);
    regions2[0].srcOffset = regions2[0].dstOffset = regions2[0].size = 0;
    regions2[1].srcOffset = regions2[1].dstOffset = regions2[1].size = 0;
    const auto trace_before_empty_copy = trace;
    copy_info2.regionCount = 0;
    copy_info2.pRegions = nullptr;
    copy2_khr(command, &copy_info2);
    assert(trace == trace_before_empty_copy);
    assert(end(command) == VK_SUCCESS);
    api_expected_copies[0] = {32, 64, 5};
    api_expected_copies[1] = {128, 256, 7};
    api_expected_copy_count = 2;
    api_expected_copy_index = 0;
    VkSubmitInfo copy2_submit{};
    copy2_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    copy2_submit.commandBufferCount = 1;
    copy2_submit.pCommandBuffers = &command;
    VkQueue copy2_queue{};
    get_queue(device, 0, 0, &copy2_queue);
    simulate_ranged_copy = true;
    assert(copy2_queue && submit(copy2_queue, 1, &copy2_submit, VK_NULL_HANDLE) == VK_SUCCESS &&
        api_expected_copy_index == 2);
    simulate_ranged_copy = false;
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped) + 73728;
    for (size_t i = 0; i < 73728; ++i) {
        const unsigned char expected = i >= 64 && i < 69 ?
            static_cast<unsigned char>(((32 + i - 64) * 37 + 11) & 0xff) :
            i >= 256 && i < 263 ?
            static_cast<unsigned char>(((128 + i - 256) * 37 + 11) & 0xff) : 0xcc;
        assert(base[i] == expected);
    }
    // Restore the destination sentinel for the subsequent independent copy test.
    std::memset(base, 0xcc, 73728);
    unmap_memory(device, memory);
    assert(reset_buffer(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    VkBufferCopy2 bad_regions2[] = {
        {VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, 0, 512, 4},
        {VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, 0, 510, 4},
    };
    copy_info2.regionCount = 2;
    copy_info2.pRegions = bad_regions2;
    const auto before_bad_copy2 = trace;
    copy2_khr(command, &copy_info2);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && trace == before_bad_copy2);
    assert(reset_buffer(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    VkBufferCopy2 shared_backing_regions[] = {
        {VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, 0, 16, 4},
        {VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, 32, 0, 4},
    };
    copy_info2.dstBuffer = source;
    copy_info2.pRegions = shared_backing_regions;
    copy2(command, &copy_info2);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(submit(copy2_queue, 1, &copy2_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_bad_copy2);
    VkBuffer late_destination{};
    assert(create_buffer(device, &buffer_info, nullptr, &late_destination) == VK_SUCCESS);
    copy_info2.dstBuffer = late_destination;

    assert(reset_buffer(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    copy2(command, &copy_info2);
    assert(end(command) == VK_SUCCESS);

    VkBufferCopy2 late_valid_region{VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, 0, 16, 4};
    copy_info2.regionCount = 1;
    copy_info2.pRegions = &late_valid_region;
    assert(begin(second_command, &begin_info) == VK_SUCCESS);
    copy2_khr(second_command, &copy_info2);
    assert(end(second_command) == VK_SUCCESS);

    assert(bind_memory(device, late_destination, memory, 0) == VK_SUCCESS);
    const auto before_late_submit = trace;
    assert(submit(copy2_queue, 1, &copy2_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_late_submit);

    api_expected_copies[0] = {0, 16, 4};
    api_expected_copy_count = 1;
    api_expected_copy_index = 0;
    copy2_submit.pCommandBuffers = &second_command;
    simulate_ranged_copy = true;
    assert(submit(copy2_queue, 1, &copy2_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    simulate_ranged_copy = false;
    assert(api_expected_copy_index == 1);
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped);
    for (size_t i = 0; i < 64; ++i) {
        const size_t source_index = i >= 16 && i < 20 ? i - 16 : i;
        assert(base[i] == static_cast<unsigned char>((source_index * 37 + 11) & 0xff));
    }
    for (size_t i = 16; i < 20; ++i)
        base[i] = static_cast<unsigned char>((i * 37 + 11) & 0xff);
    unmap_memory(device, memory);
    assert(reset_buffer(second_command, 0) == VK_SUCCESS);
    assert(reset_buffer(command, 0) == VK_SUCCESS);
    destroy_buffer(device, late_destination, nullptr);
    const unsigned char tiny_update[4] = {1, 2, 3, 4};
    assert(begin(command, &begin_info) == VK_SUCCESS);
    aligned_allocator_state callback_state{};
    constexpr size_t over_pointer_alignment = 256;
    auto *callback_memory = static_cast<unsigned char *>(aligned_allocate(&callback_state,
        32, over_pointer_alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
    assert(callback_memory && !(reinterpret_cast<uintptr_t>(callback_memory) &
        (over_pointer_alignment - 1)) && aligned_allocation_size(callback_memory) == 32);
    std::memset(callback_memory, 0x5a, 32);
    callback_state.fail_next_reallocation = true;
    auto *failed_reallocation = static_cast<unsigned char *>(aligned_reallocate(
        &callback_state, callback_memory, 64, over_pointer_alignment,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
    assert(!failed_reallocation && callback_state.freed == 0 &&
        aligned_allocation_size(callback_memory) == 32);
    for (size_t i = 0; i < 32; ++i) assert(callback_memory[i] == 0x5a);
    callback_memory = static_cast<unsigned char *>(aligned_reallocate(&callback_state,
        callback_memory, 64, over_pointer_alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
    assert(callback_memory && !(reinterpret_cast<uintptr_t>(callback_memory) &
        (over_pointer_alignment - 1)) && aligned_allocation_size(callback_memory) == 64 &&
        callback_state.freed == 1 && callback_state.reallocated == 1);
    for (size_t i = 0; i < 32; ++i) assert(callback_memory[i] == 0x5a);
    assert(aligned_reallocate(&callback_state, callback_memory, 0,
        over_pointer_alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) == nullptr &&
        callback_state.freed == 2 && callback_state.allocated == 2 &&
        callback_state.scope_allocations[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT] == 2);
    fail_device_allocation = true;
    update(command, destination, 0, sizeof(tiny_update), tiny_update);
    fail_device_allocation = false;
    assert(end(command) == VK_ERROR_OUT_OF_HOST_MEMORY && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    update(command, destination, 1, sizeof(tiny_update), tiny_update);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    update(command, destination, 0, 0, tiny_update);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    update(command, destination, 0, 65540, tiny_update);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    update(command, destination, 70000, sizeof(tiny_update), tiny_update);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    fill(command, destination, 1, 4, 0x12345678);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    fill(command, destination, 70000, 4, 0x12345678);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    fill(command, destination, 0, 6, 0x12345678);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    const VkMemoryBarrier invalid_access_barrier{
        VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
    pipeline_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &invalid_access_barrier,
        0, nullptr, 0, nullptr);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    pipeline_barrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 0, nullptr);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    VkMemoryBarrier2 barrier2_scopes[2]{};
    barrier2_scopes[0].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier2_scopes[0].srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier2_scopes[0].srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    barrier2_scopes[0].dstStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    barrier2_scopes[0].dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier2_scopes[1].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier2_scopes[1].srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    barrier2_scopes[1].srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier2_scopes[1].dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier2_scopes[1].dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo barrier2_info{};
    barrier2_info.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    barrier2_info.memoryBarrierCount = 2;
    barrier2_info.pMemoryBarriers = barrier2_scopes;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(command, &barrier2_info);
    assert(end(command) == VK_SUCCESS && osvgpu_vulkan_fixture_barrier2_record_count(command) == 2 &&
        osvgpu_vulkan_fixture_barrier2_scope_matches(command, 0,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_PIPELINE_STAGE_2_CLEAR_BIT,
            VK_ACCESS_2_TRANSFER_READ_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT) &&
        osvgpu_vulkan_fixture_barrier2_scope_matches(command, 1,
            VK_PIPELINE_STAGE_2_NONE, VK_PIPELINE_STAGE_2_HOST_BIT,
            VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, VK_ACCESS_2_HOST_READ_BIT));
    assert(reset_buffer(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    VkMemoryBarrier2 invalid_scopes[2] = {barrier2_scopes[0], barrier2_scopes[0]};
    invalid_scopes[1].srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier2_info.pMemoryBarriers = invalid_scopes;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2(command, &barrier2_info);
    assert(osvgpu_vulkan_fixture_barrier2_record_count(command) == 0 &&
        end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
    // Specific accesses still require a compatible stage on each side.
    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned kind = 0; kind < 2; ++kind) {
            VkMemoryBarrier2 invalid = barrier2_scopes[0];
            VkPipelineStageFlags2 stage = kind == 0 ? VK_PIPELINE_STAGE_2_CLEAR_BIT : VK_PIPELINE_STAGE_2_NONE;
            VkAccessFlags2 access = VK_ACCESS_2_TRANSFER_READ_BIT;
            if (side == 0) { invalid.srcStageMask = stage; invalid.srcAccessMask = access; }
            else { invalid.dstStageMask = stage; invalid.dstAccessMask = access; }
            barrier2_info.memoryBarrierCount = 1; barrier2_info.pMemoryBarriers = &invalid;
            assert(begin(command, &begin_info) == VK_SUCCESS);
            osvgpu_vulkan_fixture_cmd_pipeline_barrier2(command, &barrier2_info);
            assert(end(command) == VK_ERROR_INITIALIZATION_FAILED && reset_buffer(command, 0) == VK_SUCCESS);
        }
    }
    barrier2_info.memoryBarrierCount = 2;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier2_info.pMemoryBarriers = barrier2_scopes;
    osvgpu_vulkan_fixture_fail_command_record_allocation_after(3);
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2(command, &barrier2_info);
    osvgpu_vulkan_fixture_fail_command_record_allocation_after(-1);
    assert(osvgpu_vulkan_fixture_barrier2_record_count(command) == 0);
    assert(end(command) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    const VkBufferCopy regions[] = {{1, 5, 3}, {1000, 2000, 65480}};
    copy(command, source, destination, 2, regions);
    const VkBufferCopy self_disjoint{68000, 69000, 3};
    copy(command, source, source, 1, &self_disjoint);
    assert(end(command) == VK_SUCCESS);
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command;
    VkQueue queue{};
    get_queue(device, 0, 0, &queue);
    assert(queue);

    device_allocator_state sync_allocator_state{};
    VkAllocationCallbacks sync_allocator{};
    sync_allocator.pUserData = &sync_allocator_state;
    sync_allocator.pfnAllocation = device_allocate;
    sync_allocator.pfnFree = device_free;
    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    fail_device_allocation = true;
    VkFence allocation_failed_fence{};
    assert(create_fence(device, &fence_info, &sync_allocator,
        &allocation_failed_fence) == VK_ERROR_OUT_OF_HOST_MEMORY && !allocation_failed_fence);
    fail_device_allocation = false;
    VkFence initially_signaled{};
    assert(create_fence(device, &fence_info, &sync_allocator, &initially_signaled) ==
        VK_SUCCESS && initially_signaled);
    fence_info.flags = 0;
    VkFence copy_fence{};
    assert(create_fence(device, &fence_info, &sync_allocator, &copy_fence) ==
        VK_SUCCESS && copy_fence);
    VkFence rejected_fence = initially_signaled;
    fence_info.flags = 2;
    assert(create_fence(device, &fence_info, nullptr, &rejected_fence) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected_fence);
    fence_info.flags = 0;
    VkFenceCreateInfo unsupported_fence = fence_info;
    unsupported_fence.pNext = &unsupported_fence;
    assert(create_fence(device, &unsupported_fence, nullptr, &rejected_fence) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected_fence);
    const VkFence pair_for_wait[] = {initially_signaled, copy_fence};
    assert(get_fence_status(device, initially_signaled) == VK_SUCCESS &&
        get_fence_status(device, copy_fence) == VK_NOT_READY);
    assert(wait_for_fences(device, 2, pair_for_wait, VK_FALSE, 0) == VK_SUCCESS &&
        wait_for_fences(device, 2, pair_for_wait, VK_TRUE, 0) == VK_TIMEOUT);
    assert(reset_fences(device, 1, &initially_signaled) == VK_SUCCESS &&
        get_fence_status(device, initially_signaled) == VK_NOT_READY &&
        wait_for_fences(device, 1, &initially_signaled, VK_TRUE, 0) == VK_TIMEOUT &&
        wait_for_fences(device, 1, &initially_signaled, VK_TRUE, 5000000) == VK_TIMEOUT);
    assert(reset_fences(device, 0, nullptr) == VK_ERROR_INITIALIZATION_FAILED);

    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkSemaphore ready_semaphore{}, next_semaphore{};
    assert(create_semaphore(device, &semaphore_info, &sync_allocator, &ready_semaphore) ==
        VK_SUCCESS && ready_semaphore);
    assert(create_semaphore(device, &semaphore_info, &sync_allocator, &next_semaphore) ==
        VK_SUCCESS && next_semaphore);
    VkSemaphore rejected_semaphore{};
    semaphore_info.flags = 1;
    assert(create_semaphore(device, &semaphore_info, nullptr, &rejected_semaphore) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected_semaphore);
    semaphore_info.flags = 0;

    // A binary semaphore belongs to its creating device. Rejected use from a
    // peer queue must leave the peer's semaphore intact and usable.
    VkDevice peer_device{};
    assert(create_device_api(physical, &device_info, nullptr, &peer_device) ==
        VK_SUCCESS && peer_device);
    const auto peer_get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(
        gdpa(peer_device, "vkGetDeviceQueue"));
    const auto peer_create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(
        gdpa(peer_device, "vkCreateSemaphore"));
    const auto peer_destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(
        gdpa(peer_device, "vkDestroySemaphore"));
    assert(peer_get_queue && peer_create_semaphore && peer_destroy_semaphore);
    VkQueue peer_queue{};
    peer_get_queue(peer_device, 0, 0, &peer_queue);
    VkSemaphore peer_semaphore{};
    assert(peer_queue && peer_create_semaphore(peer_device, &semaphore_info,
        nullptr, &peer_semaphore) == VK_SUCCESS && peer_semaphore);
    const auto before_cross_device = trace;
    VkSubmitInfo foreign_signal{};
    foreign_signal.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    foreign_signal.signalSemaphoreCount = 1;
    foreign_signal.pSignalSemaphores = &peer_semaphore;
    assert(submit(queue, 1, &foreign_signal, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_cross_device);
    assert(submit(peer_queue, 1, &foreign_signal, VK_NULL_HANDLE) == VK_SUCCESS &&
        trace == before_cross_device);
    VkSubmitInfo foreign_wait{};
    foreign_wait.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    foreign_wait.waitSemaphoreCount = 1;
    foreign_wait.pWaitSemaphores = &peer_semaphore;
    const VkPipelineStageFlags transfer_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    foreign_wait.pWaitDstStageMask = &transfer_stage;
    assert(submit(queue, 1, &foreign_wait, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_cross_device);
    assert(submit(peer_queue, 1, &foreign_wait, VK_NULL_HANDLE) == VK_SUCCESS &&
        trace == before_cross_device);
    peer_destroy_semaphore(peer_device, peer_semaphore, nullptr);
    destroy_device_api(peer_device, nullptr);
    // The peer context replaced the fixture globals; resume the original
    // context with the command and allocation buffers returned by its submit.
    active_command = &command_final;
    active_refs = refs_final;
    std::puts("PASS binary semaphore cross-device signal/wait rejection preserves owner state");

    api_expected_copies[0] = {1, 5, 3};
    api_expected_copies[1] = {1000, 2000, 65280};
    api_expected_copies[2] = {66280, 67280, 200};
    api_expected_copies[3] = {68000, 69000, 3};
    api_expected_copy_count = 4;
    api_expected_copy_index = 0;
    simulate_ranged_copy = true;
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = &ready_semaphore;
    HANDLE entered = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    assert(entered);
    fence_wait_args waiter{wait_for_fences, device, copy_fence, VK_ERROR_UNKNOWN};
    HANDLE waiter_thread = start_fence_wait(&waiter, entered);
    assert(submit(queue, 1, &submit_info, copy_fence) == VK_SUCCESS);
    finish_fence_wait(waiter_thread, entered, &waiter, VK_SUCCESS);
    assert(get_fence_status(device, copy_fence) == VK_SUCCESS &&
        wait_for_fences(device, 1, &copy_fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    assert(api_expected_copy_index == api_expected_copy_count);
    simulate_ranged_copy = false;

    // Binary signal/wait state follows VkSubmitInfo batch order. The prior
    // signal is consumed once, and each new signal becomes available only on
    // successful completion of its batch.
    VkSubmitInfo semaphore_batches[2]{};
    for (auto &batch : semaphore_batches)
        batch.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    semaphore_batches[0].waitSemaphoreCount = 1;
    semaphore_batches[0].pWaitSemaphores = &ready_semaphore;
    semaphore_batches[0].pWaitDstStageMask = &transfer_stage;
    semaphore_batches[0].signalSemaphoreCount = 1;
    semaphore_batches[0].pSignalSemaphores = &next_semaphore;
    semaphore_batches[1].waitSemaphoreCount = 1;
    semaphore_batches[1].pWaitSemaphores = &next_semaphore;
    semaphore_batches[1].pWaitDstStageMask = &transfer_stage;
    semaphore_batches[1].signalSemaphoreCount = 1;
    semaphore_batches[1].pSignalSemaphores = &ready_semaphore;
    // Fail in a later batch after both semaphores have been planned. Neither
    // committed state nor reservations may leak into the next submission.
    VkSubmitInfo rollback_batches[3] = {semaphore_batches[0], semaphore_batches[1], {}};
    rollback_batches[2].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    rollback_batches[2].signalSemaphoreCount = 1;
    rollback_batches[2].pSignalSemaphores = &ready_semaphore;
    osvgpu_vulkan_fixture_fail_semaphore_allocation_after(1);
    assert(submit(queue, 2, semaphore_batches, VK_NULL_HANDLE) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    osvgpu_vulkan_fixture_fail_semaphore_allocation_after(-1);
    assert(submit(queue, 3, rollback_batches, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(submit(queue, 2, semaphore_batches, VK_NULL_HANDLE) == VK_SUCCESS);
    VkSubmitInfo recycle_semaphore{};
    recycle_semaphore.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    recycle_semaphore.waitSemaphoreCount = 1;
    recycle_semaphore.pWaitSemaphores = &ready_semaphore;
    recycle_semaphore.pWaitDstStageMask = &transfer_stage;
    recycle_semaphore.signalSemaphoreCount = 1;
    recycle_semaphore.pSignalSemaphores = &ready_semaphore;
    assert(submit(queue, 1, &recycle_semaphore, VK_NULL_HANDLE) == VK_SUCCESS);
    const auto before_invalid_sync = trace;
    const VkSemaphore duplicate_waits[] = {ready_semaphore, ready_semaphore};
    const VkPipelineStageFlags duplicate_stages[] = {transfer_stage, transfer_stage};
    VkSubmitInfo bad_wait{};
    bad_wait.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    bad_wait.waitSemaphoreCount = 2;
    bad_wait.pWaitSemaphores = duplicate_waits;
    bad_wait.pWaitDstStageMask = duplicate_stages;
    assert(submit(queue, 1, &bad_wait, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_invalid_sync);
    bad_wait.waitSemaphoreCount = 1;
    bad_wait.pWaitSemaphores = &ready_semaphore;
    bad_wait.pWaitDstStageMask = &duplicate_stages[0];
    const VkPipelineStageFlags unsupported_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    bad_wait.pWaitDstStageMask = &unsupported_stage;
    assert(submit(queue, 1, &bad_wait, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_invalid_sync);
    const VkPipelineStageFlags host_stage = VK_PIPELINE_STAGE_HOST_BIT;
    bad_wait.pWaitDstStageMask = &host_stage;
    assert(submit(queue, 1, &bad_wait, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_invalid_sync);
    // A rejected preflight must leave an unsignaled submit fence reusable.
    // In particular, it must not leak the temporary in-flight reservation.
    assert(reset_fences(device, 1, &copy_fence) == VK_SUCCESS &&
        get_fence_status(device, copy_fence) == VK_NOT_READY &&
        submit(queue, 1, &bad_wait, copy_fence) == VK_ERROR_INITIALIZATION_FAILED &&
        get_fence_status(device, copy_fence) == VK_NOT_READY &&
        reset_fences(device, 1, &copy_fence) == VK_SUCCESS &&
        get_fence_status(device, copy_fence) == VK_NOT_READY &&
        submit(queue, 0, nullptr, copy_fence) == VK_SUCCESS &&
        get_fence_status(device, copy_fence) == VK_SUCCESS && trace == before_invalid_sync);
    bad_wait.pWaitDstStageMask = &transfer_stage;
    assert(submit(queue, 1, &bad_wait, VK_NULL_HANDLE) == VK_SUCCESS);
    VkSubmitInfo no_work{};
    no_work.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    assert(submit(queue, 0, nullptr, initially_signaled) == VK_SUCCESS &&
        get_fence_status(device, initially_signaled) == VK_SUCCESS);
    assert(submit(queue, 1, &no_work, initially_signaled) ==
        VK_ERROR_INITIALIZATION_FAILED && get_fence_status(device, initially_signaled) == VK_SUCCESS);
    const VkFence any_ready[] = {copy_fence, initially_signaled};
    assert(wait_for_fences(device, 2, any_ready, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    const VkFence all_ready[] = {copy_fence, initially_signaled};
    assert(reset_fences(device, 2, all_ready) == VK_SUCCESS &&
        wait_for_fences(device, 2, all_ready, VK_FALSE, 0) == VK_TIMEOUT);
    assert(submit(queue, 1, &no_work, initially_signaled) == VK_SUCCESS &&
        get_fence_status(device, initially_signaled) == VK_SUCCESS);
    assert(submit(queue, 1, &no_work, VK_NULL_HANDLE) == VK_SUCCESS);

    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped);
    for (size_t i = 0; i < 73728; ++i) {
        const unsigned char expected = (i >= 5 && i < 8) ?
            static_cast<unsigned char>(((i - 5 + 1) * 37 + 11) & 0xff) :
            i >= 2000 && i < 67480 ?
            static_cast<unsigned char>(((i - 2000 + 1000) * 37 + 11) & 0xff) : 0xcc;
        assert(base[73728 + i] == expected);
    }
    assert(base[69000] == static_cast<unsigned char>((68000 * 37 + 11) & 0xff) &&
        base[69001] == static_cast<unsigned char>((68001 * 37 + 11) & 0xff) &&
        base[69002] == static_cast<unsigned char>((68002 * 37 + 11) & 0xff));
    unmap_memory(device, memory);

    // The command stream owns update data captured at record time and preserves
    // copy/fill/update/barrier order across two command buffers in one submit.
    assert(begin(command, &begin_info) == VK_SUCCESS);
    VkMemoryBarrier all_stages_barrier{};
    all_stages_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    all_stages_barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    all_stages_barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    pipeline_barrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_DEPENDENCY_BY_REGION_BIT,
        1, &all_stages_barrier, 0, nullptr, 0, nullptr);
    VkMemoryBarrier host_access_barrier{};
    host_access_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host_access_barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    host_access_barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    pipeline_barrier(command, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host_access_barrier,
        0, nullptr, 0, nullptr);
    VkMemoryBarrier host_to_transfer{};
    host_to_transfer.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host_to_transfer.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    host_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    pipeline_barrier(command, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &host_to_transfer,
        0, nullptr, 0, nullptr);
    barrier2_info.pMemoryBarriers = barrier2_scopes;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2(command, &barrier2_info);
    VkMemoryBarrier transfer_read_barrier{};
    transfer_read_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    transfer_read_barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    transfer_read_barrier.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    pipeline_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &transfer_read_barrier,
        0, nullptr, 0, nullptr);
    unsigned char max_update[65536];
    for (size_t i = 0; i < sizeof(max_update); ++i)
        max_update[i] = static_cast<unsigned char>((i * 13 + 7) & 0xff);
    update(command, destination, 0, sizeof(max_update), max_update);
    const unsigned char first_update_byte = max_update[0];
    max_update[0] ^= 0xff;
    fill(command, destination, 4, VK_WHOLE_SIZE, 0xa1b2c3d4u);
    VkBufferMemoryBarrier same_family_barrier{};
    same_family_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    same_family_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    same_family_barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    same_family_barrier.srcQueueFamilyIndex = 0;
    same_family_barrier.dstQueueFamilyIndex = 0;
    same_family_barrier.buffer = destination;
    same_family_barrier.offset = 128;
    same_family_barrier.size = 64;
    pipeline_barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr,
        1, &same_family_barrier, 0, nullptr);
    const VkBufferCopy mixed_copy{20, 1, 3};
    copy(command, source, destination, 1, &mixed_copy);
    unsigned char small_update[8] = {0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17};
    update(command, destination, 100, sizeof(small_update), small_update);
    small_update[0] = 0xee;
    assert(end(command) == VK_SUCCESS);

    begin_info.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    assert(begin(second_command, &begin_info) == VK_SUCCESS);
    begin_info.flags = 0;
    unsigned char later_update[8] = {0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87};
    update(second_command, destination, 104, sizeof(later_update), later_update);
    later_update[0] = 0xee;
    fill(second_command, destination, 116, 12, 0x01020304u);
    VkBufferMemoryBarrier2 transfer_to_host{};
    transfer_to_host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
    transfer_to_host.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    transfer_to_host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    transfer_to_host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    transfer_to_host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    transfer_to_host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    transfer_to_host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    transfer_to_host.buffer = destination;
    transfer_to_host.size = VK_WHOLE_SIZE;
    VkDependencyInfo buffer_dependency{};
    buffer_dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    buffer_dependency.bufferMemoryBarrierCount = 1;
    buffer_dependency.pBufferMemoryBarriers = &transfer_to_host;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2(second_command, &buffer_dependency);
    assert(end(second_command) == VK_SUCCESS);
    api_expected_copies[0] = {0, 0, 65280};
    api_expected_copies[1] = {65280, 65280, 256};
    api_expected_copies[2] = {0, 4, 65280};
    api_expected_copies[3] = {65280, 65284, 4716};
    api_expected_copies[4] = {20, 1, 3};
    api_expected_copies[5] = {0, 100, 8};
    api_expected_copies[6] = {0, 104, 8};
    api_expected_copies[7] = {0, 116, 12};
    api_expected_copies[8] = {0, 104, 8};
    api_expected_copies[9] = {0, 116, 12};
    api_expected_copy_count = 10;
    api_expected_copy_index = 0;
    const UINT before_staging_failure = api_resource_count;
    constexpr UINT staging_failure_attempt = 3;
    // Fail after two successful allocations, including one in a later command buffer.
    fail_buffer_create_at_count = before_staging_failure + staging_failure_attempt;
    const VkFence transfer_fence = copy_fence;
    VkCommandBuffer repeated_staging_commands[] = {command, second_command, second_command};
    submit_info.commandBufferCount = 3;
    submit_info.pCommandBuffers = repeated_staging_commands;
    submit_info.signalSemaphoreCount = 0;
    submit_info.pSignalSemaphores = nullptr;
    assert(get_fence_status(device, transfer_fence) == VK_NOT_READY);
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped) + requirements.size;
    const std::vector<unsigned char> destination_before_failure(base, base + requirements.size);
    unmap_memory(device, memory);
    simulate_ranged_copy = true;
    const VkPipelineStageFlags submit_wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo allocation_probe = submit_info;
    allocation_probe.waitSemaphoreCount = 1;
    allocation_probe.pWaitSemaphores = &ready_semaphore;
    allocation_probe.pWaitDstStageMask = &submit_wait_stage;
    allocation_probe.signalSemaphoreCount = 1;
    allocation_probe.pSignalSemaphores = &ready_semaphore;
    for (int allocation = 0; allocation < 5; ++allocation) {
        osvgpu_vulkan_fixture_fail_submit_allocation_after(allocation);
        assert(submit(queue, 1, &allocation_probe, transfer_fence) == VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(api_resource_count == before_staging_failure && api_expected_copy_index == 0 &&
            osvgpu_vulkan_fixture_pending_occurrences(command) == 0 &&
            !osvgpu_vulkan_fixture_fence_in_flight(transfer_fence));
    }
    osvgpu_vulkan_fixture_fail_submit_allocation_after(-1);
    osvgpu_vulkan_fixture_fail_command_allocation_after(2);
    assert(submit(queue, 1, &submit_info, transfer_fence) == VK_ERROR_OUT_OF_HOST_MEMORY);
    osvgpu_vulkan_fixture_fail_command_allocation_after(-1);
    assert(osvgpu_vulkan_fixture_pending_occurrences(command) == 0 &&
        osvgpu_vulkan_fixture_pending_occurrences(second_command) == 0 &&
        !osvgpu_vulkan_fixture_fence_in_flight(transfer_fence));
    observed_primary = command;
    observed_repeated = second_command;
    observed_repeated_count = 2;
    observed_fence = transfer_fence;
    assert(submit(queue, 1, &submit_info, transfer_fence) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY &&
        get_fence_status(device, transfer_fence) == VK_NOT_READY &&
        api_expected_copy_index == 0 && api_resource_count == before_staging_failure + staging_failure_attempt);
    assert(observed_pending_calls && osvgpu_vulkan_fixture_pending_occurrences(command) == 0 &&
        osvgpu_vulkan_fixture_pending_occurrences(second_command) == 0 &&
        !osvgpu_vulkan_fixture_fence_in_flight(transfer_fence));
    observed_primary = nullptr;
    fail_buffer_create_at_count = 0;
    for (UINT i = before_staging_failure; i < api_resource_count; ++i)
        assert(!api_resources[i].live);
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped) + requirements.size;
    assert(std::memcmp(base, destination_before_failure.data(), destination_before_failure.size()) == 0);
    unmap_memory(device, memory);
    const UINT first_staging_resource = api_resource_count;
    fail_buffer_destroy = true;
    assert(submit(queue, 1, &submit_info, transfer_fence) == VK_SUCCESS &&
        wait_for_fences(device, 1, &transfer_fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS &&
        api_expected_copy_index == api_expected_copy_count &&
        api_resource_count == first_staging_resource + 7);
    std::puts("PASS Vulkan staging rollback after two prepared allocations");
    simulate_ranged_copy = false;
    for (UINT i = first_staging_resource; i < api_resource_count; ++i)
        assert(api_resources[i].live);
    fail_buffer_destroy = false;
    assert(submit(queue, 0, nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
    for (UINT i = first_staging_resource; i < api_resource_count; ++i)
        assert(!api_resources[i].live);
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped) + 73728;
    for (size_t i = 0; i < 73728; ++i) {
        unsigned char expected = 0xcc;
        if (!i) expected = first_update_byte;
        else if (i < 4) expected = static_cast<unsigned char>(((19 + i) * 37 + 11) & 0xff);
        else if (i < 70000) {
            const unsigned char pattern[4] = {0xd4, 0xc3, 0xb2, 0xa1};
            expected = pattern[(i - 4) & 3];
            if (i >= 100 && i < 104) expected = static_cast<unsigned char>(0x10 + i - 100);
            if (i >= 104 && i < 112) expected = static_cast<unsigned char>(0x80 + i - 104);
            if (i >= 116 && i < 128) {
                const unsigned char fill_pattern[4] = {0x04, 0x03, 0x02, 0x01};
                expected = fill_pattern[(i - 116) & 3];
            }
        }
        assert(base[i] == expected);
    }
    unmap_memory(device, memory);
    std::puts("PASS public vkCmdUpdateBuffer/vkCmdFillBuffer/vkCmdPipelineBarrier: record-time data ownership, max/chunked updates, whole-size tail, ordered mixed submissions, barriers, exact guards and teardown retry");

    // Secondary execution is replayed in-place between primary commands. Both
    // update payloads and the caller's command array are changed after record.
    command_info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    command_info.commandBufferCount = 1;
    VkCommandPool secondary_pool{};
    assert(create_pool(device, &pool_info, nullptr, &secondary_pool) == VK_SUCCESS &&
        secondary_pool);
    command_info.commandPool = secondary_pool;
    VkCommandBuffer secondary{};
    assert(allocate_commands(device, &command_info, &secondary) == VK_SUCCESS && secondary);
    VkCommandBufferInheritanceInfo inheritance{};
    inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
    VkCommandBufferBeginInfo secondary_begin{};
    secondary_begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    secondary_begin.pInheritanceInfo = &inheritance;
    assert(begin(secondary, &begin_info) == VK_ERROR_INITIALIZATION_FAILED);
    VkCommandBufferBeginInfo bad_secondary_begin = secondary_begin;
    bad_secondary_begin.flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    assert(begin(secondary, &bad_secondary_begin) == VK_ERROR_INITIALIZATION_FAILED);
    assert(begin(secondary, &secondary_begin) == VK_SUCCESS);
    execute_commands(secondary, 1, &secondary);
    assert(end(secondary) == VK_ERROR_INITIALIZATION_FAILED &&
        reset_buffer(secondary, 0) == VK_SUCCESS);
    secondary_begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    assert(begin(secondary, &secondary_begin) == VK_SUCCESS);
    VkMemoryBarrier secondary_barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    pipeline_barrier(secondary, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &secondary_barrier, 0, nullptr, 0, nullptr);
    unsigned char primary_first[4] = {1, 1, 1, 1};
    unsigned char secondary_bytes[4] = {2, 2, 2, 2};
    unsigned char primary_last[4] = {4, 4, 4, 4};
    update(secondary, destination, 300, 4, secondary_bytes);
    std::memset(secondary_bytes, 9, sizeof(secondary_bytes));
    fill(secondary, destination, 304, 4, 0x33333333);
    const VkBufferCopy secondary_copy{10, 308, 4};
    copy(secondary, source, destination, 1, &secondary_copy);
    secondary_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    secondary_barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    pipeline_barrier(secondary, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &secondary_barrier, 0, nullptr, 0, nullptr);
    assert(end(secondary) == VK_SUCCESS);
    assert(begin(second_command, &begin_info) == VK_SUCCESS);
    device_allocation_fail_countdown = 1;
    execute_commands(second_command, 1, &secondary);
    device_allocation_fail_countdown = -1;
    assert(end(second_command) == VK_ERROR_OUT_OF_HOST_MEMORY &&
        reset_buffer(second_command, 0) == VK_SUCCESS);
    const UINT frees_before_reset = command_allocator_state.freed;
    assert(reset_buffer(command, 0) == VK_SUCCESS);
    assert(command_allocator_state.freed > frees_before_reset);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    update(command, destination, 300, 4, primary_first);
    VkCommandBuffer execute_array[1] = {secondary};
    execute_commands(command, 1, execute_array);
    execute_array[0] = VK_NULL_HANDLE;
    update(command, destination, 300, 4, primary_last);
    assert(end(command) == VK_SUCCESS);
    const UINT allocations_before_trim = command_allocator_state.allocated;
    const UINT frees_before_trim = command_allocator_state.freed;
    trim_pool(device, pool, 0);
    assert(command_allocator_state.allocated == allocations_before_trim &&
        command_allocator_state.freed == frees_before_trim);
    api_expected_copies[0] = {0, 300, 4};
    api_expected_copies[1] = {0, 300, 4};
    api_expected_copies[2] = {0, 304, 4};
    api_expected_copies[3] = {10, 308, 4};
    api_expected_copies[4] = {0, 300, 4};
    api_expected_copy_count = 5;
    api_expected_copy_index = 0;
    simulate_ranged_copy = true;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command;
    submit_info.signalSemaphoreCount = 0;
    submit_info.pSignalSemaphores = nullptr;
    osvgpu_vulkan_fixture_fail_command_allocation_after(1);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_OUT_OF_HOST_MEMORY);
    osvgpu_vulkan_fixture_fail_command_allocation_after(-1);
    assert(osvgpu_vulkan_fixture_pending_occurrences(command) == 0 &&
        osvgpu_vulkan_fixture_pending_occurrences(secondary) == 0);
    observed_primary = command;
    observed_repeated = secondary;
    observed_repeated_count = 1;
    observed_fence = VK_NULL_HANDLE;
    observed_pending_calls = 0;
    VkCommandBuffer caller_command = command;
    submit_info.pCommandBuffers = &caller_command;
    // The fixture callback changes the caller array after validation, during
    // staging. Execution must still use the original reserved command.
    submit_input_to_clear = &caller_command;
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
        api_expected_copy_index == api_expected_copy_count);
    assert(!submit_input_to_clear && caller_command == VK_NULL_HANDLE);
    submit_info.pCommandBuffers = &command;
    assert(observed_pending_calls && osvgpu_vulkan_fixture_pending_occurrences(command) == 0 &&
        osvgpu_vulkan_fixture_pending_occurrences(secondary) == 0);
    observed_primary = nullptr;
    simulate_ranged_copy = false;
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped) + 73728;
    for (UINT i = 300; i < 304; ++i) assert(base[i] == 4);
    for (UINT i = 304; i < 308; ++i) assert(base[i] == 0x33);
    for (UINT i = 308; i < 312; ++i)
        assert(base[i] == static_cast<unsigned char>(((10 + i - 308) * 37 + 11) & 0xff));
    assert(base[299] == 0xa1 && base[312] == 0xd4);
    unmap_memory(device, memory);

    std::puts("PASS vkTrimCommandPoolKHR: reset releases recording storage and trim preserves executable commands and guard bytes");

    // Resetting a referenced secondary invalidates its primary before any
    // transport work. Direct queue submission of the secondary is rejected.
    const UINT before_invalid_submit = api_expected_copy_index;
    VkSubmitInfo secondary_submit = submit_info;
    secondary_submit.pCommandBuffers = &secondary;
    assert(submit(queue, 1, &secondary_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && api_expected_copy_index == before_invalid_submit);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && api_expected_copy_index == before_invalid_submit);
    assert(reset_buffer(secondary, 0) == VK_SUCCESS);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == before_invalid_submit);
    assert(begin(secondary, &secondary_begin) == VK_SUCCESS && end(secondary) == VK_SUCCESS);
    assert(reset_buffer(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    execute_array[0] = secondary;
    execute_commands(command, 1, execute_array);
    assert(end(command) == VK_SUCCESS);
    destroy_pool(device, secondary_pool, nullptr);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && api_expected_copy_index == before_invalid_submit);
    std::puts("PASS secondary vkCmdExecuteCommands: recorded order and payload ownership, barriers/copy/fill/update replay, guards, direct-submit rejection, reset invalidation");

    destroy_buffer(device, source, &callbacks);
    MEMORY_BASIC_INFORMATION page{};
    assert(VirtualQuery(base, &page, sizeof(page)) && page.State == MEM_COMMIT);
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped);
    assert(base[1] == static_cast<unsigned char>((1 * 37 + 11) & 0xff) &&
        base[69000] == static_cast<unsigned char>((68000 * 37 + 11) & 0xff));
    unmap_memory(device, memory);
    VkBuffer replacement{};
    assert(create_buffer(device, &buffer_info, &callbacks, &replacement) == VK_SUCCESS && replacement);
    assert(bind_memory(device, replacement, memory, 0) == VK_SUCCESS);
    assert(map_memory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped);
    base = static_cast<unsigned char *>(mapped);
    assert(base[1] == static_cast<unsigned char>((1 * 37 + 11) & 0xff));

    /* A failed synchronous destroy keeps the allocation and mapped pages alive. */
    fail_buffer_destroy = true;
    destroy_buffer(device, replacement, &callbacks);
    free_memory(device, memory, &callbacks);
    assert(osvgpu_vulkan_fixture_buffer_gpu_address(device, replacement) == 0);
    assert(map_memory(device, memory, 0, 1, 0, &double_map) == VK_ERROR_MEMORY_MAP_FAILED);
    assert(VirtualQuery(base, &page, sizeof(page)) && page.State == MEM_COMMIT);
    fail_buffer_destroy = false;
    api_expected_copy_count = api_expected_copy_index = 0;
    assert(submit(queue, 0, nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
    destroy_buffer(device, destination, &callbacks);
    assert(VirtualQuery(base, &page, sizeof(page)) && page.State == MEM_FREE);
    trim_pool(device, pool, 0);
    destroy_pool(device, pool, nullptr);
    destroy_semaphore(device, ready_semaphore, &sync_allocator);
    destroy_semaphore(device, next_semaphore, &sync_allocator);
    destroy_fence(device, initially_signaled, &sync_allocator);
    destroy_fence(device, copy_fence, &sync_allocator);
    assert(sync_allocator_state.allocated == sync_allocator_state.freed + 1);
    destroy_device_api(device, nullptr);
    assert(callbacks_state.allocated == callbacks_state.freed + 1 &&
        callbacks_state.callbacks_under_device_lock == 0 &&
        command_allocator_state.allocated == command_allocator_state.freed + 2 &&
        api_resource_count == 18 + staging_failure_attempt);
    for (UINT i = 0; i < api_resource_count; ++i) assert(!api_resources[i].live);

    VkDevice teardown_device{};
    assert(create_device_api(physical, &device_info, nullptr, &teardown_device) == VK_SUCCESS);
    VkCommandPool teardown_pool{};
    assert(create_pool(teardown_device, &pool_info, nullptr, &teardown_pool) == VK_SUCCESS);
    command_info.commandPool = teardown_pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VkCommandBuffer teardown_primary{};
    assert(allocate_commands(teardown_device, &command_info, &teardown_primary) == VK_SUCCESS);
    command_info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    VkCommandBuffer teardown_secondary{};
    assert(allocate_commands(teardown_device, &command_info, &teardown_secondary) == VK_SUCCESS);
    assert(begin(teardown_secondary, &secondary_begin) == VK_SUCCESS &&
        end(teardown_secondary) == VK_SUCCESS && begin(teardown_primary, &begin_info) == VK_SUCCESS);
    const VkCommandBuffer teardown_execute[] = {teardown_secondary};
    execute_commands(teardown_primary, 1, teardown_execute);
    assert(end(teardown_primary) == VK_SUCCESS);
    VkBuffer teardown_texel_buffer{};
    VkDeviceMemory teardown_texel_memory{};
    assert(create_buffer(teardown_device, &texel_info, nullptr,
        &teardown_texel_buffer) == VK_SUCCESS);
    assert(allocate_memory(teardown_device, &texel_allocation, nullptr,
        &teardown_texel_memory) == VK_SUCCESS);
    const UINT teardown_texel_resource = api_resource_count;
    assert(bind_memory(teardown_device, teardown_texel_buffer, teardown_texel_memory, 0) ==
        VK_SUCCESS && api_resource_count == teardown_texel_resource + 1);
    view_info.buffer = teardown_texel_buffer;
    view_info.offset = 0;
    view_info.range = VK_WHOLE_SIZE;
    view_allocator_state.lock_probe_device = teardown_device;
    VkBufferView teardown_view{};
    assert(create_buffer_view(teardown_device, &view_info, &view_allocator, &teardown_view) ==
        VK_SUCCESS && teardown_view);
    assert(view_allocator_state.allocated == 3 && view_allocator_state.freed == 2);
    destroy_device_api(teardown_device, nullptr);
    assert(view_allocator_state.freed == 3 &&
        view_allocator_state.callbacks_under_device_lock == 0 &&
        !api_resources[teardown_texel_resource].live);

    /* A destroy failure survives VkDevice destruction until a retry can prove
     * synchronous release; both the KMT parent and user pages stay retained. */
    trace.clear();
    VkDevice pending_device{};
    assert(create_device_api(physical, &device_info, nullptr, &pending_device) == VK_SUCCESS);
    buffer_info.size = 4096;
    VkBuffer pending_buffer{};
    assert(create_buffer(pending_device, &buffer_info, &callbacks, &pending_buffer) == VK_SUCCESS);
    VkMemoryAllocateInfo pending_info{};
    pending_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    pending_info.allocationSize = 4096;
    VkDeviceMemory pending_memory{};
    assert(allocate_memory(pending_device, &pending_info, &callbacks, &pending_memory) == VK_SUCCESS);
    assert(bind_memory(pending_device, pending_buffer, pending_memory, 0) == VK_SUCCESS);
    assert(map_memory(pending_device, pending_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    void *pending_base = mapped;
    invalid_buffer_destroy = true;
    destroy_buffer(pending_device, pending_buffer, &callbacks);
    free_memory(pending_device, pending_memory, &callbacks);
    destroy_device_api(pending_device, nullptr);
    assert(VirtualQuery(pending_base, &page, sizeof(page)) && page.State == MEM_COMMIT);
    invalid_buffer_destroy = false;
    VkDevice retry_device{};
    assert(create_device_api(physical, &device_info, nullptr, &retry_device) == VK_SUCCESS);
    assert(VirtualQuery(pending_base, &page, sizeof(page)) && page.State == MEM_FREE);
    destroy_device_api(retry_device, nullptr);
    buffer_api_mode = false;
    std::puts("PASS public Vulkan memory/buffer entrypoints: 1 GiB final-byte mapping, full-heap small-page rejection, rounded exhaustion/reuse, 4096th-slot reuse, callback rollback/unlocked callbacks, exact copies, guards, lifetime and retry");
}

static void test_shader_module_lifecycle(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api, VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    test_shader_module_reallocation_contract();
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
    const auto create = reinterpret_cast<PFN_vkCreateShaderModule>(
        gdpa(device, "vkCreateShaderModule"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyShaderModule>(
        gdpa(device, "vkDestroyShaderModule"));
    assert(create && destroy &&
        gipa(instance, "vkCreateShaderModule") == gdpa(device, "vkCreateShaderModule") &&
        gipa(instance, "vkDestroyShaderModule") == gdpa(device, "vkDestroyShaderModule"));
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = sizeof(shader_module_fixture);
    info.pCode = shader_module_fixture;
    VkShaderModule rejected = reinterpret_cast<VkShaderModule>(static_cast<uintptr_t>(1));
    assert(create(device, &info, nullptr, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
    VkShaderModuleCreateInfo invalid = info;
    invalid.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = info; invalid.flags = 1;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = info; invalid.pNext = &invalid;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = info; invalid.pCode = nullptr;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = info; invalid.codeSize = sizeof(uint32_t) - 1;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = info; invalid.codeSize = 0;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);

    shader_module_allocator_state state{};
    shader_module_allocator_state compatible_state{};
    state.fail_at = 0;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = shader_module_allocate;
    allocator.pfnReallocation = shader_module_reallocate;
    allocator.pfnFree = shader_module_free;
    VkAllocationCallbacks missing_reallocation = allocator;
    missing_reallocation.pfnReallocation = nullptr;
    assert(create(device, &info, &missing_reallocation, &rejected) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected);
    assert(create(device, &info, &allocator, &rejected) == VK_ERROR_OUT_OF_HOST_MEMORY && !rejected);
    assert(state.allocation_count == 1 && state.free_count == 0);
    state.fail_at = 2;
    assert(create(device, &info, &allocator, &rejected) == VK_ERROR_OUT_OF_HOST_MEMORY && !rejected);
    assert(state.allocation_count == 3 && state.free_count == 1);
    state.fail_at = UINT32_MAX;

    uint32_t caller_code[sizeof(shader_module_fixture) / sizeof(shader_module_fixture[0])];
    std::memcpy(caller_code, shader_module_fixture, sizeof(caller_code));
    VkShaderModuleCreateInfo caller_info = info;
    caller_info.pCode = caller_code;
    VkShaderModule module{};
    assert(create(device, &caller_info, &allocator, &module) == VK_SUCCESS && module);
    assert(state.allocation_count == 5 && state.free_count == 1 &&
        state.sizes[4] == sizeof(caller_code) &&
        std::memcmp(state.allocations[4], caller_code, sizeof(caller_code)) == 0);
    caller_code[0] ^= 0xffffffffu;
    assert(std::memcmp(state.allocations[4], shader_module_fixture, sizeof(caller_code)) == 0);
    VkDevice other{};
    assert(create_device_api(physical, &device_info, nullptr, &other) == VK_SUCCESS && other);
    const auto other_destroy = reinterpret_cast<PFN_vkDestroyShaderModule>(
        gdpa(other, "vkDestroyShaderModule"));
    other_destroy(other, module, &allocator);
    destroy(device, VK_NULL_HANDLE, nullptr);
    destroy(VK_NULL_HANDLE, module, &allocator);
    destroy(device, module, nullptr);
    assert(state.free_count == 1);
    VkAllocationCallbacks compatible = allocator;
    compatible.pUserData = &compatible_state;
    compatible.pfnAllocation = shader_module_wrapper_allocate;
    compatible.pfnReallocation = shader_module_wrapper_reallocate;
    compatible.pfnFree = shader_module_wrapper_free;
    VkAllocationCallbacks incomplete_destroy = compatible;
    incomplete_destroy.pfnReallocation = nullptr;
    destroy(device, module, &incomplete_destroy);
    assert(state.free_count == 1);
    destroy(device, module, &compatible);
    assert(state.free_count == 3 && compatible_state.free_count == 0);
    destroy(device, module, &compatible);
    assert(state.free_count == 3 && compatible_state.free_count == 0);

    VkShaderModule default_module{};
    assert(create(device, &info, nullptr, &default_module) == VK_SUCCESS && default_module);
    destroy(device, default_module, &compatible);
    destroy(device, default_module, nullptr);

    VkShaderModule teardown{};
    assert(create(device, &info, &allocator, &teardown) == VK_SUCCESS && teardown);
    assert(state.allocation_count == 7 && state.free_count == 3);
    destroy_device_api(device, nullptr);
    assert(state.free_count == 5);
    assert_shader_module_allocations_released(state);
    assert_shader_module_allocations_released(compatible_state);
    destroy_device_api(other, nullptr);
    std::puts("PASS Vulkan shader modules: device dispatch, SPIR-V byte ownership, create contract, allocator OOM/pairing, owner checks and device teardown");
}

static void test_sampler_create_chain(VkDevice device, VkSamplerCreateInfo info,
    PFN_vkCreateSampler create, PFN_vkDestroySampler destroy)
{
    shader_module_allocator_state state{};
    state.fail_at = UINT32_MAX;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = shader_module_allocate;
    allocator.pfnReallocation = shader_module_reallocate;
    allocator.pfnFree = shader_module_free;

    // An acyclic chain of structures the device does not support is skipped:
    // one private to a layer, then one asking for min-reduction filtering,
    // which needs an extension the device does not offer.
    VkSamplerReductionModeCreateInfo reduction{};
    reduction.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO;
    reduction.reductionMode = VK_SAMPLER_REDUCTION_MODE_MIN;
    layer_private_create_info layer{layer_private_stype, nullptr, 0x5a5a5a5a5a5a5a5aull};
    for (const void *second : {static_cast<const void *>(nullptr),
            static_cast<const void *>(&reduction)}) {
        layer.pNext = second;
        info.pNext = &layer;
        const unsigned allocated = state.allocation_count;
        const unsigned freed = state.free_count;
        VkSampler sampler{};
        assert(create(device, &info, &allocator, &sampler) == VK_SUCCESS && sampler);
        assert(state.allocation_count == allocated + 1 && state.free_count == freed);
        destroy(device, sampler, &allocator);
        assert(state.free_count == freed + 1);
        assert(info.pNext == &layer && layer.sType == layer_private_stype &&
            layer.pNext == second && layer.payload == 0x5a5a5a5a5a5a5a5aull);
    }
    assert_shader_module_allocations_released(state);

    // Skipping does not weaken the checks on the sampler state itself.
    info.pNext = &layer;
    VkSamplerCreateInfo anisotropic = info;
    anisotropic.anisotropyEnable = VK_TRUE;
    anisotropic.maxAnisotropy = 4.0f;
    const unsigned allocated = state.allocation_count;
    VkSampler sampler = reinterpret_cast<VkSampler>(static_cast<uintptr_t>(1));
    assert(create(device, &anisotropic, &allocator, &sampler) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !sampler);

    // A looping chain is refused before anything is allocated, here with a
    // loop that does not return to the first node.
    layer_private_create_info loop_tail{layer_private_stype, nullptr, 0};
    layer_private_create_info loop_head{layer_private_stype, &loop_tail, 0};
    loop_tail.pNext = &loop_head;
    layer.pNext = &loop_head;
    sampler = reinterpret_cast<VkSampler>(static_cast<uintptr_t>(1));
    assert(create(device, &info, &allocator, &sampler) ==
        VK_ERROR_INITIALIZATION_FAILED && !sampler);
    assert(state.allocation_count == allocated);
    std::puts("PASS Vulkan sampler pNext: unsupported structures skipped, loops refused, allocator balanced");
}

static void test_sampler_lifecycle(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api, VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
    const auto create = reinterpret_cast<PFN_vkCreateSampler>(gdpa(device, "vkCreateSampler"));
    const auto destroy = reinterpret_cast<PFN_vkDestroySampler>(gdpa(device, "vkDestroySampler"));
    assert(create && destroy &&
        gipa(instance, "vkCreateSampler") == gdpa(device, "vkCreateSampler") &&
        gipa(instance, "vkDestroySampler") == gdpa(device, "vkDestroySampler"));
    const auto get_families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    get_families(physical, &families, &family);
    assert(families == 1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    const auto get_features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(
        gipa(instance, "vkGetPhysicalDeviceFeatures"));
    VkPhysicalDeviceFeatures features{};
    get_features(physical, &features);
    assert(!features.samplerAnisotropy);
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxAnisotropy = 1.0f;
    info.maxLod = 0.0f;
    info.compareOp = VK_COMPARE_OP_MAX_ENUM;
    info.borderColor = VK_BORDER_COLOR_MAX_ENUM;
    VkSampler sampler = reinterpret_cast<VkSampler>(static_cast<uintptr_t>(1));
    assert(create(device, &info, nullptr, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
    VkSamplerCreateInfo invalid = info;
    invalid.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_INITIALIZATION_FAILED && !sampler);
    invalid = info; invalid.flags = 1;
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_INITIALIZATION_FAILED && !sampler);
    invalid = info; invalid.pNext = &invalid;
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_INITIALIZATION_FAILED && !sampler);
    invalid = info; invalid.minLod = 1.0f; invalid.maxLod = 0.0f;
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_INITIALIZATION_FAILED && !sampler);
    invalid = info; invalid.anisotropyEnable = VK_TRUE; invalid.maxAnisotropy = 4.0f;
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_FEATURE_NOT_PRESENT && !sampler);
    invalid = info; invalid.addressModeU = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_FEATURE_NOT_PRESENT && !sampler);
    invalid = info; invalid.mipLodBias = 2.25f; // beyond maxSamplerLodBias
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_INITIALIZATION_FAILED && !sampler);
    invalid = info; invalid.unnormalizedCoordinates = VK_TRUE;
    invalid.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    assert(create(device, &invalid, nullptr, &sampler) == VK_ERROR_INITIALIZATION_FAILED && !sampler);

    test_sampler_create_chain(device, info, create, destroy);

    shader_module_allocator_state state{};
    state.fail_at = UINT32_MAX;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = shader_module_allocate;
    allocator.pfnReallocation = shader_module_reallocate;
    allocator.pfnFree = shader_module_free;
    VkAllocationCallbacks malformed = allocator;
    malformed.pfnReallocation = nullptr;
    assert(create(device, &info, &malformed, &sampler) == VK_ERROR_INITIALIZATION_FAILED && !sampler);
    state.fail_at = 0;
    assert(create(device, &info, &allocator, &sampler) == VK_ERROR_OUT_OF_HOST_MEMORY && !sampler);
    state.fail_at = UINT32_MAX;
    assert(create(device, &info, &allocator, &sampler) == VK_SUCCESS && sampler);
    VkDevice other{};
    assert(create_device_api(physical, &device_info, nullptr, &other) == VK_SUCCESS && other);
    const auto other_destroy = reinterpret_cast<PFN_vkDestroySampler>(
        gdpa(other, "vkDestroySampler"));
    other_destroy(other, sampler, &allocator);
    destroy(device, sampler, nullptr);
    assert(state.free_count == 0);
    destroy(device, sampler, &malformed);
    assert(state.free_count == 0);
    destroy(device, sampler, &allocator);
    assert(state.free_count == 1);
    destroy(device, sampler, &allocator);
    assert(state.free_count == 1);
    const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gipa(instance, "vkGetPhysicalDeviceProperties"));
    assert(get_properties);
    VkPhysicalDeviceProperties properties{};
    get_properties(physical, &properties);
    const uint32_t sampler_limit = properties.limits.maxSamplerAllocationCount;
    assert(sampler_limit == 4000);
    VkAllocationCallbacks concurrent_allocator{};
    concurrent_allocator.pfnAllocation = [](void *, size_t bytes, size_t alignment,
        VkSystemAllocationScope) -> void * { return _aligned_malloc(bytes, alignment); };
    concurrent_allocator.pfnReallocation = [](void *, void *memory, size_t bytes,
        size_t alignment, VkSystemAllocationScope) -> void * {
        return _aligned_realloc(memory, bytes, alignment);
    };
    concurrent_allocator.pfnFree = [](void *, void *memory) { _aligned_free(memory); };
    std::vector<VkSampler> samplers(sampler_limit);
    constexpr uint32_t worker_count = 8;
    std::thread workers[worker_count];
    for (uint32_t worker = 0; worker < worker_count; ++worker) {
        workers[worker] = std::thread([&, worker] {
            for (uint32_t i = worker; i < sampler_limit; i += worker_count) {
                assert(create(device, &info, &concurrent_allocator, &samplers[i]) == VK_SUCCESS);
                assert(samplers[i]);
            }
        });
    }
    for (auto &worker : workers) worker.join();

    assert(create(device, &info, &allocator, &sampler) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY && !sampler);
    assert_shader_module_allocations_released(state);
    destroy(device, samplers.back(), &concurrent_allocator);
    assert(create(device, &info, &concurrent_allocator, &samplers.back()) == VK_SUCCESS);

    for (uint32_t worker = 0; worker < worker_count; ++worker) {
        workers[worker] = std::thread([&, worker] {
            for (uint32_t i = worker; i < sampler_limit; i += worker_count)
                destroy(device, samplers[i], &concurrent_allocator);
        });
    }
    for (auto &worker : workers) worker.join();

    VkSampler teardown{};
    assert(create(device, &info, &allocator, &teardown) == VK_SUCCESS && teardown);
    destroy_device_api(device, nullptr);
    assert(state.free_count == 3);
    assert_shader_module_allocations_released(state);
    destroy_device_api(other, nullptr);
    std::puts("PASS Vulkan samplers: device dispatch, create validation, unsupported anisotropy gate, allocator rollback/pairing, owner checks and device teardown; GPU sampling remains unadvertised");
}

static void test_shader_module_device_allocator_inheritance(PFN_vkGetDeviceProcAddr gdpa,
    PFN_vkCreateDevice create_device_api, PFN_vkDestroyDevice destroy_device_api,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    shader_module_allocator_state state{};
    state.fail_at = UINT32_MAX;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = shader_module_allocate;
    allocator.pfnReallocation = shader_module_reallocate;
    allocator.pfnFree = shader_module_free;
    VkDevice device{};
    assert(create_device_api(physical, &device_info, &allocator, &device) == VK_SUCCESS && device);
    const auto create = reinterpret_cast<PFN_vkCreateShaderModule>(
        gdpa(device, "vkCreateShaderModule"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyShaderModule>(
        gdpa(device, "vkDestroyShaderModule"));
    assert(create && destroy && state.allocation_count == 1);
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = sizeof(shader_module_fixture);
    info.pCode = shader_module_fixture;
    VkShaderModule module{};
    state.fail_at = state.allocation_count;
    assert(create(device, &info, nullptr, &module) == VK_ERROR_OUT_OF_HOST_MEMORY && !module);
    assert(state.allocation_count == 2 && state.free_count == 0);
    state.fail_at = state.allocation_count + 1;
    assert(create(device, &info, nullptr, &module) == VK_ERROR_OUT_OF_HOST_MEMORY && !module);
    assert(state.allocation_count == 4 && state.free_count == 1);
    state.fail_at = UINT32_MAX;
    assert(create(device, &info, nullptr, &module) == VK_SUCCESS && module);
    assert(state.allocation_count == 6 && state.free_count == 1);
    destroy(device, module, nullptr);
    assert(state.free_count == 3);
    destroy_device_api(device, nullptr);
    assert(state.free_count == 4);
    assert_shader_module_allocations_released(state);
    std::puts("PASS Vulkan shader modules: null object allocator inherits device callbacks for object and SPIR-V bytes, OOM rollback and frees");
}

static void test_shader_module_instance_allocator_inheritance(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkCreateDevice create_device_api, PFN_vkDestroyDevice destroy_device_api,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *),
    const VkDeviceCreateInfo &device_info)
{
    shader_module_allocator_state state{};
    state.fail_at = UINT32_MAX;
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &state;
    allocator.pfnAllocation = shader_module_allocate;
    allocator.pfnReallocation = shader_module_reallocate;
    allocator.pfnFree = shader_module_free;
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    assert(create_instance);
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance instance{};
    assert(create_instance(&instance_info, &allocator, &instance) == VK_SUCCESS && instance);
    assert(state.allocation_count == 1);
    const auto enumerate_adapter = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
        gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    assert(enumerate_adapter && set_backend);
    set_backend(instance, &fixture_discovery_backend);
    VkPhysicalDevice physical{};
    uint32_t count = 1;
    assert(enumerate_adapter(instance, luid, &count, &physical) == VK_SUCCESS &&
        count == 1 && physical);
    const uint32_t discovery_allocations = state.allocation_count;
    const uint32_t discovery_frees = state.free_count;
    assert(discovery_allocations == 3 && discovery_frees == 0);
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    assert(gdpa);
    const auto create = reinterpret_cast<PFN_vkCreateShaderModule>(
        gdpa(device, "vkCreateShaderModule"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyShaderModule>(
        gdpa(device, "vkDestroyShaderModule"));
    assert(create && destroy);
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = sizeof(shader_module_fixture);
    info.pCode = shader_module_fixture;
    VkShaderModule module{};
    state.fail_at = state.allocation_count;
    assert(create(device, &info, nullptr, &module) == VK_ERROR_OUT_OF_HOST_MEMORY && !module);
    assert(state.allocation_count == discovery_allocations + 1 &&
        state.free_count == discovery_frees);
    state.fail_at = state.allocation_count + 1;
    assert(create(device, &info, nullptr, &module) == VK_ERROR_OUT_OF_HOST_MEMORY && !module);
    assert(state.allocation_count == discovery_allocations + 3 &&
        state.free_count == discovery_frees + 1);
    state.fail_at = UINT32_MAX;
    assert(create(device, &info, nullptr, &module) == VK_SUCCESS && module);
    assert(state.allocation_count == discovery_allocations + 5 &&
        state.free_count == discovery_frees + 1);
    destroy(device, module, nullptr);
    assert(state.free_count == discovery_frees + 3);
    destroy_device_api(device, nullptr);
    const auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(instance, "vkDestroyInstance"));
    assert(destroy_instance);
    destroy_instance(instance, &allocator);
    assert(state.allocation_count == discovery_allocations + 5 &&
        state.free_count == discovery_frees + 6);
    assert_shader_module_allocations_released(state);
    std::puts("PASS Vulkan shader modules: null object allocator inherits instance callbacks through device, OOM rollback and frees");
}

static void test_public_host_events(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *),
    VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
    const auto create = reinterpret_cast<PFN_vkCreateEvent>(gdpa(device, "vkCreateEvent"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyEvent>(gdpa(device, "vkDestroyEvent"));
    const auto get = reinterpret_cast<PFN_vkGetEventStatus>(gdpa(device, "vkGetEventStatus"));
    const auto set = reinterpret_cast<PFN_vkSetEvent>(gdpa(device, "vkSetEvent"));
    const auto reset = reinterpret_cast<PFN_vkResetEvent>(gdpa(device, "vkResetEvent"));
    const auto cmd_set = osvgpu_vulkan_fixture_cmd_set_event;
    const auto cmd_reset = osvgpu_vulkan_fixture_cmd_reset_event;
    const auto cmd_wait = osvgpu_vulkan_fixture_cmd_wait_events;
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(device, "vkGetDeviceQueue"));
    const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(gdpa(device, "vkQueueSubmit"));
    assert(create && destroy && get && set && reset && cmd_set && cmd_reset && cmd_wait &&
        get_queue && submit);
    const char *names[] = {"vkCreateEvent", "vkDestroyEvent", "vkGetEventStatus",
        "vkSetEvent", "vkResetEvent"};
    for (const char *name : names) assert(gipa(instance, name) == gdpa(device, name));

    VkEventCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    VkEvent rejected = reinterpret_cast<VkEvent>(static_cast<uintptr_t>(1));
    VkEventCreateInfo invalid = create_info;
    invalid.flags = 1;
    assert(create(device, &invalid, nullptr, &rejected) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = create_info;
    invalid.pNext = &invalid;
    assert(create(device, &invalid, nullptr, &rejected) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected);
    assert(create(device, &create_info, nullptr, nullptr) == VK_ERROR_INITIALIZATION_FAILED);

    aligned_allocator_state event_allocator_state{};
    VkAllocationCallbacks event_allocator{};
    event_allocator.pUserData = &event_allocator_state;
    event_allocator.pfnAllocation = aligned_allocate;
    event_allocator.pfnReallocation = aligned_reallocate;
    event_allocator.pfnFree = aligned_free;
    aligned_allocator_state callback_state{};
    constexpr size_t over_pointer_alignment = 256;
    auto *callback_memory = static_cast<unsigned char *>(aligned_allocate(&callback_state,
        32, over_pointer_alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
    assert(callback_memory && !(reinterpret_cast<uintptr_t>(callback_memory) &
        (over_pointer_alignment - 1)) && aligned_allocation_size(callback_memory) == 32);
    std::memset(callback_memory, 0x5a, 32);
    callback_state.fail_next_reallocation = true;
    auto *failed_reallocation = static_cast<unsigned char *>(aligned_reallocate(
        &callback_state, callback_memory, 64, over_pointer_alignment,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
    assert(!failed_reallocation && callback_state.freed == 0 &&
        aligned_allocation_size(callback_memory) == 32);
    for (size_t i = 0; i < 32; ++i) assert(callback_memory[i] == 0x5a);
    callback_memory = static_cast<unsigned char *>(aligned_reallocate(&callback_state,
        callback_memory, 64, over_pointer_alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
    assert(callback_memory && !(reinterpret_cast<uintptr_t>(callback_memory) &
        (over_pointer_alignment - 1)) && aligned_allocation_size(callback_memory) == 64 &&
        callback_state.freed == 1 && callback_state.reallocated == 1);
    for (size_t i = 0; i < 32; ++i) assert(callback_memory[i] == 0x5a);
    assert(aligned_reallocate(&callback_state, callback_memory, 0,
        over_pointer_alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) == nullptr &&
        callback_state.freed == 2 && callback_state.allocated == 2 &&
        callback_state.scope_allocations[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT] == 2);
    event_allocator_state.fail_next_allocation = true;
    assert(create(device, &create_info, &event_allocator, &rejected) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !rejected);
    VkEvent tracked{};
    assert(create(device, &create_info, &event_allocator, &tracked) == VK_SUCCESS && tracked &&
        get(device, tracked) == VK_EVENT_RESET);
    VkEvent event{};
    assert(create(device, &create_info, nullptr, &event) == VK_SUCCESS && event &&
        get(device, event) == VK_EVENT_RESET);
    assert(get(device, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        set(device, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        reset(device, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED);
    assert(set(device, event) == VK_SUCCESS && set(device, event) == VK_SUCCESS &&
        get(device, event) == VK_EVENT_SET);
    assert(reset(device, event) == VK_SUCCESS && reset(device, event) == VK_SUCCESS &&
        get(device, event) == VK_EVENT_RESET);

    event_thread_args args{device, event, set, reset, get, 0, 0};
    HANDLE writer = CreateThread(nullptr, 0, event_writer_thread, &args, 0, nullptr);
    HANDLE reader = CreateThread(nullptr, 0, event_reader_thread, &args, 0, nullptr);
    assert(writer && reader);
    assert(WaitForSingleObject(writer, INFINITE) == WAIT_OBJECT_0 &&
        WaitForSingleObject(reader, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(writer);
    CloseHandle(reader);
    assert(args.failures == 0 && get(device, event) == VK_EVENT_RESET);

    VkDevice other_device{};
    assert(create_device_api(physical, &device_info, nullptr, &other_device) == VK_SUCCESS);
    assert(get(other_device, event) == VK_ERROR_INITIALIZATION_FAILED &&
        set(other_device, event) == VK_ERROR_INITIALIZATION_FAILED &&
        reset(other_device, event) == VK_ERROR_INITIALIZATION_FAILED);
    VkEvent foreign_event{};
    assert(create(other_device, &create_info, nullptr, &foreign_event) == VK_SUCCESS &&
        foreign_event);
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(device, "vkCreateCommandPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(
        gdpa(device, "vkDestroyCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(device, "vkAllocateCommandBuffers"));
    const auto free_commands = reinterpret_cast<PFN_vkFreeCommandBuffers>(
        gdpa(device, "vkFreeCommandBuffers"));
    const auto begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        gdpa(device, "vkBeginCommandBuffer"));
    const auto end = reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(device, "vkEndCommandBuffer"));
    assert(create_pool && destroy_pool && allocate_commands && free_commands && begin && end);
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};
    assert(create_pool(device, &pool_info, nullptr, &pool) == VK_SUCCESS && pool);
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    VkCommandBuffer command{};
    assert(allocate_commands(device, &command_info, &command) == VK_SUCCESS && command);
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    cmd_set(command, foreign_event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
    free_commands(device, pool, 1, &command);
    destroy(other_device, foreign_event, nullptr);

    assert(allocate_commands(device, &command_info, &command) == VK_SUCCESS && command);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    VkMemoryBarrier event_wait_barrier{};
    event_wait_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    event_wait_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    event_wait_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    cmd_wait(command, 1, &event, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 1, &event_wait_barrier, 0, nullptr, 0, nullptr);
    assert(end(command) == VK_SUCCESS && get(device, event) == VK_EVENT_RESET);
    VkQueue queue{};
    get_queue(device, 0, 0, &queue);
    assert(queue);
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command;
    HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(entered);
    osvgpu_vulkan_fixture_observe_event_wait(device, entered);
    event_wait_submit_args wait_args{queue, submit, submit_info, VK_ERROR_UNKNOWN};
    HANDLE waiter = CreateThread(nullptr, 0, event_wait_submit_thread,
        &wait_args, 0, nullptr);
    assert(waiter && WaitForSingleObject(entered, 10000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(waiter, 0) == WAIT_TIMEOUT);
    assert(set(device, event) == VK_SUCCESS);
    assert(WaitForSingleObject(waiter, 30000) == WAIT_OBJECT_0 &&
        wait_args.result == VK_SUCCESS && get(device, event) == VK_EVENT_SET);
    std::puts("PASS Vulkan vkCmdWaitEvents: transfer memory barrier waits for public host event signal");
    CloseHandle(waiter);
    osvgpu_vulkan_fixture_observe_event_wait(device, nullptr);
    CloseHandle(entered);
    assert(reset(device, event) == VK_SUCCESS && get(device, event) == VK_EVENT_RESET);
    free_commands(device, pool, 1, &command);
    destroy_pool(device, pool, nullptr);
    destroy(other_device, tracked, &event_allocator);
    assert(get(device, tracked) == VK_EVENT_RESET && event_allocator_state.freed == 0);
    destroy_device_api(other_device, nullptr);

    aligned_allocator_state compatible_allocator_state{};
    VkAllocationCallbacks compatible_allocator{};
    compatible_allocator.pUserData = &compatible_allocator_state;
    compatible_allocator.pfnAllocation = compatible_aligned_allocate;
    compatible_allocator.pfnReallocation = compatible_aligned_reallocate;
    compatible_allocator.pfnFree = compatible_aligned_free;
    assert(set(device, tracked) == VK_SUCCESS);
    destroy(device, tracked, &compatible_allocator);
    assert(get(device, tracked) == VK_ERROR_INITIALIZATION_FAILED &&
        set(device, tracked) == VK_ERROR_INITIALIZATION_FAILED &&
        reset(device, tracked) == VK_ERROR_INITIALIZATION_FAILED &&
        event_allocator_state.freed == 1 && compatible_allocator_state.freed == 0);
    destroy(device, event, nullptr);
    destroy(device, VK_NULL_HANDLE, nullptr);

    VkEvent device_teardown_event{};
    assert(create(device, &create_info, &event_allocator, &device_teardown_event) == VK_SUCCESS &&
        device_teardown_event);
    destroy_device_api(device, nullptr);
    assert(event_allocator_state.allocation_calls == 3 &&
        event_allocator_state.allocated == 2 && event_allocator_state.freed == 2 &&
        compatible_allocator_state.freed == 0);
    // A null object allocator inherits the device allocator for allocation,
    // but null must still be supplied at destruction because creation itself
    // did not explicitly provide an allocator.
    aligned_allocator_state inherited_device_state{};
    VkAllocationCallbacks inherited_device_allocator{};
    inherited_device_allocator.pUserData = &inherited_device_state;
    inherited_device_allocator.pfnAllocation = aligned_allocate;
    inherited_device_allocator.pfnReallocation = aligned_reallocate;
    inherited_device_allocator.pfnFree = aligned_free;
    VkDevice inherited_device{};
    assert(create_device_api(physical, &device_info, &inherited_device_allocator,
        &inherited_device) == VK_SUCCESS && inherited_device &&
        inherited_device_state.scope_allocations[VK_SYSTEM_ALLOCATION_SCOPE_DEVICE] == 1);
    const auto inherited_create = reinterpret_cast<PFN_vkCreateEvent>(
        gdpa(inherited_device, "vkCreateEvent"));
    const auto inherited_destroy = reinterpret_cast<PFN_vkDestroyEvent>(
        gdpa(inherited_device, "vkDestroyEvent"));
    const auto inherited_get = reinterpret_cast<PFN_vkGetEventStatus>(
        gdpa(inherited_device, "vkGetEventStatus"));
    const UINT device_allocations_before_event = inherited_device_state.allocated;
    const UINT device_frees_before_event = inherited_device_state.freed;
    VkEvent inherited_device_event{};
    assert(inherited_create(inherited_device, &create_info, nullptr,
        &inherited_device_event) == VK_SUCCESS && inherited_device_event &&
        inherited_device_state.allocated == device_allocations_before_event + 1 &&
        inherited_device_state.scope_allocations[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT] == 1);
    inherited_destroy(inherited_device, inherited_device_event, &compatible_allocator);
    assert(inherited_get(inherited_device, inherited_device_event) == VK_EVENT_RESET &&
        inherited_device_state.freed == device_frees_before_event);
    inherited_destroy(inherited_device, inherited_device_event, nullptr);
    assert(inherited_get(inherited_device, inherited_device_event) ==
        VK_ERROR_INITIALIZATION_FAILED &&
        inherited_device_state.freed == device_frees_before_event + 1);
    destroy_device_api(inherited_device, &inherited_device_allocator);

    // With no object or device allocator, an object-scope event allocation
    // inherits the parent instance allocator and still requires null at destroy.
    const auto create_instance_api = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    const auto enumerate_adapter = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
            gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    assert(create_instance_api && enumerate_adapter && set_backend);
    aligned_allocator_state inherited_instance_state{};
    VkAllocationCallbacks inherited_instance_allocator{};
    inherited_instance_allocator.pUserData = &inherited_instance_state;
    inherited_instance_allocator.pfnAllocation = aligned_allocate;
    inherited_instance_allocator.pfnReallocation = aligned_reallocate;
    inherited_instance_allocator.pfnFree = aligned_free;
    VkInstanceCreateInfo inherited_instance_info{};
    inherited_instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance inherited_instance{};
    assert(create_instance_api(&inherited_instance_info, &inherited_instance_allocator,
        &inherited_instance) == VK_SUCCESS && inherited_instance &&
        inherited_instance_state.allocated == 1 &&
        inherited_instance_state.scope_allocations[VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE] == 1);
    set_backend(inherited_instance, &fixture_discovery_backend);
    uint32_t inherited_physical_count = 1;
    VkPhysicalDevice inherited_physical{};
    assert(enumerate_adapter(inherited_instance, luid, &inherited_physical_count,
        &inherited_physical) == VK_SUCCESS && inherited_physical_count == 1 &&
        inherited_physical);
    const UINT discovery_allocations = inherited_instance_state.allocated;
    const UINT discovery_frees = inherited_instance_state.freed;
    assert(discovery_allocations == 3 && discovery_frees == 0);
    VkDevice instance_inherited_device{};
    assert(create_device_api(inherited_physical, &device_info, nullptr,
        &instance_inherited_device) == VK_SUCCESS && instance_inherited_device);
    const auto instance_inherited_create = reinterpret_cast<PFN_vkCreateEvent>(
        gdpa(instance_inherited_device, "vkCreateEvent"));
    const auto instance_inherited_destroy = reinterpret_cast<PFN_vkDestroyEvent>(
        gdpa(instance_inherited_device, "vkDestroyEvent"));
    const auto instance_inherited_get = reinterpret_cast<PFN_vkGetEventStatus>(
        gdpa(instance_inherited_device, "vkGetEventStatus"));
    const UINT instance_allocations_before_event = inherited_instance_state.allocated;
    const UINT instance_frees_before_event = inherited_instance_state.freed;
    VkEvent instance_inherited_event{};
    assert(instance_inherited_create(instance_inherited_device, &create_info, nullptr,
        &instance_inherited_event) == VK_SUCCESS && instance_inherited_event &&
        inherited_instance_state.allocated == instance_allocations_before_event + 1 &&
        inherited_instance_state.scope_allocations[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT] == 1);
    instance_inherited_destroy(instance_inherited_device, instance_inherited_event,
        &compatible_allocator);
    assert(instance_inherited_get(instance_inherited_device, instance_inherited_event) ==
        VK_EVENT_RESET && inherited_instance_state.freed == instance_frees_before_event);
    instance_inherited_destroy(instance_inherited_device, instance_inherited_event, nullptr);
    assert(instance_inherited_get(instance_inherited_device, instance_inherited_event) ==
        VK_ERROR_INITIALIZATION_FAILED &&
        inherited_instance_state.freed == instance_frees_before_event + 1);
    destroy_device_api(instance_inherited_device, nullptr);
    const UINT discovery_frees_before_instance_destroy = inherited_instance_state.freed;
    assert(discovery_frees_before_instance_destroy == discovery_frees + 1);
    const auto destroy_instance_api = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(inherited_instance, "vkDestroyInstance"));
    assert(destroy_instance_api);
    destroy_instance_api(inherited_instance, &inherited_instance_allocator);
    assert(inherited_instance_state.allocated == discovery_allocations + 1 &&
        inherited_instance_state.freed == discovery_frees_before_instance_destroy +
            (discovery_allocations - discovery_frees) &&
        inherited_instance_state.freed == inherited_instance_state.allocated);
    std::puts("PASS Vulkan host events: dispatch, unsignaled/set/reset states, idempotence, concurrent query visibility, allocator failure/compatibility, owner and device teardown");
}

static void test_public_pipeline_caches(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api, VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *))
{
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
    const auto create = reinterpret_cast<PFN_vkCreatePipelineCache>(
        gdpa(device, "vkCreatePipelineCache"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyPipelineCache>(
        gdpa(device, "vkDestroyPipelineCache"));
    const auto get = reinterpret_cast<PFN_vkGetPipelineCacheData>(
        gdpa(device, "vkGetPipelineCacheData"));
    const auto merge = reinterpret_cast<PFN_vkMergePipelineCaches>(
        gdpa(device, "vkMergePipelineCaches"));
    assert(create && destroy && get && merge);
    const char *names[] = {"vkCreatePipelineCache", "vkDestroyPipelineCache",
        "vkGetPipelineCacheData", "vkMergePipelineCaches"};
    for (const char *name : names) assert(gipa(instance, name) == gdpa(device, name));

    const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gipa(instance, "vkGetPhysicalDeviceProperties"));
    assert(get_properties);
    VkPhysicalDeviceProperties properties{}, same_properties{};
    get_properties(physical, &properties);
    get_properties(physical, &same_properties);
    assert(!std::memcmp(properties.pipelineCacheUUID, same_properties.pipelineCacheUUID,
        VK_UUID_SIZE));
    bool uuid_nonzero = false;
    for (uint8_t byte : properties.pipelineCacheUUID) uuid_nonzero |= byte != 0;
    assert(uuid_nonzero);

    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    VkPipelineCache rejected = reinterpret_cast<VkPipelineCache>(static_cast<uintptr_t>(1));
    assert(create(device, &info, nullptr, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
    VkPipelineCacheCreateInfo invalid = info;
    invalid.flags = 1;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = info;
    invalid.pNext = &invalid;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);
    invalid = info;
    invalid.initialDataSize = 1;
    assert(create(device, &invalid, nullptr, &rejected) == VK_ERROR_INITIALIZATION_FAILED && !rejected);

    VkPipelineCache empty{};
    assert(create(device, &info, nullptr, &empty) == VK_SUCCESS && empty);
    size_t cache_size = 0;
    assert(get(device, empty, &cache_size, nullptr) == VK_SUCCESS &&
        cache_size == sizeof(VkPipelineCacheHeaderVersionOne));
    uint8_t bytes[256];
    std::memset(bytes, 0xa5, sizeof(bytes));
    size_t capacity = sizeof(bytes);
    assert(get(device, empty, &capacity, bytes) == VK_SUCCESS && capacity == cache_size);
    VkPipelineCacheHeaderVersionOne header{};
    std::memcpy(&header, bytes, sizeof(header));
    assert(header.headerSize == sizeof(header) &&
        header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
        header.vendorID == properties.vendorID && header.deviceID == properties.deviceID &&
        !std::memcmp(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE));

    std::memset(bytes, 0xa5, sizeof(bytes));
    capacity = sizeof(header) - 1;
    assert(get(device, empty, &capacity, bytes) == VK_INCOMPLETE && capacity == 0);
    for (uint8_t byte : bytes) assert(byte == 0xa5);
    capacity = sizeof(header);
    assert(get(device, empty, &capacity, bytes) == VK_SUCCESS && capacity == sizeof(header));

    static const char partial_payload[] = "partial-output-payload";
    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, empty,
        partial_payload, sizeof(partial_payload) - 1) == VK_SUCCESS);
    std::memset(bytes, 0xa5, sizeof(bytes));
    capacity = sizeof(header);
    assert(get(device, empty, &capacity, bytes) == VK_INCOMPLETE &&
        capacity == sizeof(header));
    for (size_t i = sizeof(header); i < sizeof(bytes); ++i) assert(bytes[i] == 0xa5);
    capacity = sizeof(bytes);
    assert(get(device, empty, &capacity, bytes) == VK_SUCCESS &&
        capacity == sizeof(header) + sizeof(partial_payload) - 1);

    VkPipelineCache round_trip{};
    info.initialDataSize = cache_size;
    info.pInitialData = bytes;
    assert(create(device, &info, nullptr, &round_trip) == VK_SUCCESS && round_trip);
    capacity = sizeof(bytes);
    uint8_t round_trip_bytes[256]{};
    assert(get(device, round_trip, &capacity, round_trip_bytes) == VK_SUCCESS &&
        capacity == cache_size && !std::memcmp(bytes, round_trip_bytes, cache_size));

    uint8_t incompatible[sizeof(header) + 5];
    std::memcpy(incompatible, bytes, sizeof(header));
    std::memset(incompatible + sizeof(header), 0x71, 5);
    VkPipelineCacheHeaderVersionOne bad_header{};
    std::memcpy(&bad_header, incompatible, sizeof(bad_header));
    bad_header.vendorID ^= 0x100u;
    std::memcpy(incompatible, &bad_header, sizeof(bad_header));
    info.initialDataSize = sizeof(incompatible);
    info.pInitialData = incompatible;
    VkPipelineCache ignored{};
    assert(create(device, &info, nullptr, &ignored) == VK_SUCCESS && ignored);
    capacity = sizeof(round_trip_bytes);
    assert(get(device, ignored, &capacity, round_trip_bytes) == VK_SUCCESS &&
        capacity == sizeof(header));
    std::memcpy(incompatible, bytes, sizeof(header));
    std::memcpy(&bad_header, incompatible, sizeof(bad_header));
    bad_header.pipelineCacheUUID[0] ^= 0xff;
    std::memcpy(incompatible, &bad_header, sizeof(bad_header));
    assert(create(device, &info, nullptr, &rejected) == VK_SUCCESS && rejected);
    capacity = sizeof(round_trip_bytes);
    assert(get(device, rejected, &capacity, round_trip_bytes) == VK_SUCCESS &&
        capacity == sizeof(header));
    destroy(device, rejected, nullptr);
    destroy(device, ignored, nullptr);
    info.initialDataSize = sizeof(header) - 1;
    info.pInitialData = bytes;
    VkPipelineCache truncated{};
    assert(create(device, &info, nullptr, &truncated) == VK_SUCCESS && truncated);
    capacity = sizeof(round_trip_bytes);
    assert(get(device, truncated, &capacity, round_trip_bytes) == VK_SUCCESS &&
        capacity == sizeof(header));
    destroy(device, truncated, nullptr);
    info.initialDataSize = 0;
    info.pInitialData = nullptr;

    device_allocator_state allocator_state{};
    VkAllocationCallbacks allocator{};
    allocator.pUserData = &allocator_state;
    allocator.pfnAllocation = device_allocate;
    allocator.pfnReallocation = device_reallocate;
    allocator.pfnFree = device_free;
    device_allocation_fail_countdown = 1; // object allocation succeeds, data allocation fails
    assert(create(device, &info, &allocator, &rejected) == VK_ERROR_OUT_OF_HOST_MEMORY && !rejected &&
        allocator_state.allocated == 2 && allocator_state.freed == 1);
    device_allocation_fail_countdown = -1;

    VkPipelineCache source_a{}, source_b{}, destination{};
    assert(create(device, &info, nullptr, &source_a) == VK_SUCCESS && source_a);
    assert(create(device, &info, nullptr, &source_b) == VK_SUCCESS && source_b);
    assert(create(device, &info, &allocator, &destination) == VK_SUCCESS && destination &&
        allocator_state.allocated == 4 && allocator_state.freed == 1);
    static const char payload_base[] = "base/";
    static const char payload_a[] = "source-A";
    static const char payload_b[] = "source-B";
    static const char payload_c[] = "source-C";
    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, destination,
        payload_base, sizeof(payload_base) - 1) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, source_a,
        payload_a, sizeof(payload_a) - 1) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, source_b,
        payload_b, sizeof(payload_b) - 1) == VK_SUCCESS);

    cache_size = 0;
    assert(get(device, source_a, &cache_size, nullptr) == VK_SUCCESS &&
        cache_size == sizeof(header) + sizeof(payload_a) - 1);
    capacity = sizeof(bytes);
    assert(get(device, source_a, &capacity, bytes) == VK_SUCCESS && capacity == cache_size);
    info.initialDataSize = cache_size;
    info.pInitialData = bytes;
    VkPipelineCache compatible{};
    assert(create(device, &info, nullptr, &compatible) == VK_SUCCESS && compatible);
    capacity = sizeof(round_trip_bytes);
    assert(get(device, compatible, &capacity, round_trip_bytes) == VK_SUCCESS &&
        capacity == cache_size && !std::memcmp(bytes, round_trip_bytes, cache_size));
    info.initialDataSize = 0;
    info.pInitialData = nullptr;

    VkPipelineCache sources[] = {source_a, source_b, source_a};
    assert(merge(device, destination, 3, sources) == VK_SUCCESS);
    cache_size = 0;
    assert(get(device, destination, &cache_size, nullptr) == VK_SUCCESS &&
        cache_size == sizeof(header) + sizeof(payload_base) - 1 +
            sizeof(payload_a) - 1 + sizeof(payload_b) - 1);
    capacity = sizeof(bytes);
    assert(get(device, destination, &capacity, bytes) == VK_SUCCESS && capacity == cache_size);
    uint8_t expected[sizeof(header) + sizeof(payload_base) + sizeof(payload_a) + sizeof(payload_b) - 3];
    std::memcpy(expected, round_trip_bytes, sizeof(header));
    size_t expected_size = sizeof(header);
    std::memcpy(expected + expected_size, payload_base, sizeof(payload_base) - 1);
    expected_size += sizeof(payload_base) - 1;
    std::memcpy(expected + expected_size, payload_a, sizeof(payload_a) - 1);
    expected_size += sizeof(payload_a) - 1;
    std::memcpy(expected + expected_size, payload_b, sizeof(payload_b) - 1);
    expected_size += sizeof(payload_b) - 1;
    assert(expected_size == cache_size && !std::memcmp(bytes, expected, cache_size));
    uint8_t merged_before[sizeof(bytes)];
    std::memcpy(merged_before, bytes, cache_size);
    assert(merge(device, destination, 1, &source_a) == VK_SUCCESS);
    capacity = sizeof(bytes);
    assert(get(device, destination, &capacity, bytes) == VK_SUCCESS && capacity == cache_size &&
        !std::memcmp(bytes, merged_before, cache_size));

    VkPipelineCache overlap_a{}, overlap_b{}, overlap_ab{};
    assert(create(device, &info, nullptr, &overlap_a) == VK_SUCCESS && overlap_a);
    assert(create(device, &info, nullptr, &overlap_b) == VK_SUCCESS && overlap_b);
    assert(create(device, &info, nullptr, &overlap_ab) == VK_SUCCESS && overlap_ab);
    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, overlap_a,
        "a", 1) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, overlap_b,
        "b", 1) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, overlap_ab,
        "ab", 2) == VK_SUCCESS);
    VkPipelineCache overlap_sources[] = {overlap_b, overlap_ab};
    assert(merge(device, overlap_a, 2, overlap_sources) == VK_SUCCESS);
    uint8_t overlap_bytes[64];
    std::memset(overlap_bytes, 0xcd, sizeof(overlap_bytes));
    size_t overlap_capacity = sizeof(overlap_bytes);
    assert(get(device, overlap_a, &overlap_capacity, overlap_bytes) == VK_SUCCESS &&
        overlap_capacity == sizeof(header) + 2 &&
        !std::memcmp(overlap_bytes, &header, sizeof(header)) &&
        !std::memcmp(overlap_bytes + sizeof(header), "ab", 2));
    for (size_t i = overlap_capacity; i < sizeof(overlap_bytes); ++i)
        assert(overlap_bytes[i] == 0xcd);
    destroy(device, overlap_a, nullptr);
    destroy(device, overlap_b, nullptr);
    destroy(device, overlap_ab, nullptr);

    assert(osvgpu_vulkan_fixture_append_pipeline_cache_payload(device, source_b,
        payload_c, sizeof(payload_c) - 1) == VK_SUCCESS);
    device_allocation_fail_countdown = 0;
    assert(merge(device, destination, 1, &source_b) == VK_ERROR_OUT_OF_HOST_MEMORY);
    device_allocation_fail_countdown = -1;
    capacity = sizeof(bytes);
    assert(get(device, destination, &capacity, bytes) == VK_SUCCESS && capacity == cache_size &&
        !std::memcmp(bytes, merged_before, cache_size));
    assert(merge(device, destination, 1, &destination) == VK_ERROR_INITIALIZATION_FAILED);
    assert(merge(device, destination, 0, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
    assert(get(device, VK_NULL_HANDLE, &capacity, bytes) == VK_ERROR_INITIALIZATION_FAILED);

    VkDevice other_device{};
    assert(create_device_api(physical, &device_info, nullptr, &other_device) == VK_SUCCESS);
    assert(get(other_device, source_a, &capacity, bytes) == VK_ERROR_INITIALIZATION_FAILED);
    destroy(other_device, source_a, nullptr);
    capacity = sizeof(bytes);
    assert(get(device, source_a, &capacity, bytes) == VK_SUCCESS);
    destroy_device_api(other_device, nullptr);

    destroy(device, source_a, nullptr);
    destroy(device, source_b, nullptr);
    destroy(device, compatible, nullptr);
    destroy(device, round_trip, nullptr);
    destroy(device, empty, nullptr);
    device_allocator_state compatible_destroy_state{};
    VkAllocationCallbacks compatible_destroy_allocator{};
    compatible_destroy_allocator.pUserData = &compatible_destroy_state;
    compatible_destroy_allocator.pfnAllocation = compatible_device_allocate;
    compatible_destroy_allocator.pfnReallocation = compatible_device_reallocate;
    compatible_destroy_allocator.pfnFree = compatible_device_free;
    destroy(device, destination, &compatible_destroy_allocator);
    assert(allocator_state.allocated == 7 && allocator_state.freed == 5 &&
        compatible_destroy_state.freed == 0);
    VkPipelineCache device_teardown{};
    assert(create(device, &info, &allocator, &device_teardown) == VK_SUCCESS && device_teardown &&
        allocator_state.allocated == 9 && allocator_state.freed == 5);
    destroy_device_api(device, nullptr);
    assert(allocator_state.allocated == 9 && allocator_state.freed == 7);

    VkAllocationCallbacks instance_allocator{};
    device_allocator_state instance_allocator_state{};
    instance_allocator.pUserData = &instance_allocator_state;
    instance_allocator.pfnAllocation = device_allocate;
    instance_allocator.pfnReallocation = device_reallocate;
    instance_allocator.pfnFree = device_free;
    const auto create_instance_api = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    assert(create_instance_api);
    VkInstanceCreateInfo inherited_instance_info{};
    inherited_instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance inherited_instance{};
    assert(create_instance_api(&inherited_instance_info, &instance_allocator,
        &inherited_instance) == VK_SUCCESS && inherited_instance);
    assert(set_backend);
    set_backend(inherited_instance, &fixture_discovery_backend);
    const auto enumerate_adapter = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
            gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    assert(enumerate_adapter);
    uint32_t inherited_physical_count = 1;
    VkPhysicalDevice inherited_physical{};
    assert(enumerate_adapter(inherited_instance, luid, &inherited_physical_count,
        &inherited_physical) == VK_SUCCESS && inherited_physical_count == 1 &&
        inherited_physical);
    const UINT discovery_allocations = instance_allocator_state.allocated;
    const UINT discovery_frees = instance_allocator_state.freed;
    assert(discovery_allocations == 3 && discovery_frees == 0);
    const auto destroy_instance_api = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(inherited_instance, "vkDestroyInstance"));
    assert(destroy_instance_api && instance_allocator_state.allocated == discovery_allocations &&
        instance_allocator_state.freed == discovery_frees);

    VkAllocationCallbacks inherited_device_allocator{};
    device_allocator_state inherited_device_state{};
    inherited_device_allocator.pUserData = &inherited_device_state;
    inherited_device_allocator.pfnAllocation = device_allocate;
    inherited_device_allocator.pfnReallocation = device_reallocate;
    inherited_device_allocator.pfnFree = device_free;
    VkDevice inherited_device{};
    assert(create_device_api(inherited_physical, &device_info,
        &inherited_device_allocator, &inherited_device) == VK_SUCCESS && inherited_device);
    auto inherited_create = reinterpret_cast<PFN_vkCreatePipelineCache>(
        gdpa(inherited_device, "vkCreatePipelineCache"));
    auto inherited_destroy = reinterpret_cast<PFN_vkDestroyPipelineCache>(
        gdpa(inherited_device, "vkDestroyPipelineCache"));
    assert(inherited_create && inherited_destroy);
    VkPipelineCacheCreateInfo inherited_info{};
    inherited_info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    device_allocator_state cache_level_state{};
    VkAllocationCallbacks cache_level_allocator{};
    cache_level_allocator.pUserData = &cache_level_state;
    cache_level_allocator.pfnAllocation = device_allocate;
    cache_level_allocator.pfnReallocation = device_reallocate;
    cache_level_allocator.pfnFree = device_free;
    VkPipelineCache explicit_cache{};
    assert(inherited_create(inherited_device, &inherited_info, &cache_level_allocator,
        &explicit_cache) == VK_SUCCESS && explicit_cache);
    assert(inherited_device_state.allocated == 1 && cache_level_state.allocated == 2 &&
        cache_level_state.cache_scope_allocated == 2);
    inherited_destroy(inherited_device, explicit_cache, &cache_level_allocator);
    assert(cache_level_state.freed == 2);
    VkPipelineCache inherited_cache{};
    assert(inherited_create(inherited_device, &inherited_info, nullptr,
        &inherited_cache) == VK_SUCCESS && inherited_cache);
    assert(inherited_device_state.allocated == 3 && inherited_device_state.freed == 0 &&
        inherited_device_state.cache_scope_allocated == 2 &&
        instance_allocator_state.allocated == discovery_allocations);
    inherited_destroy(inherited_device, inherited_cache, nullptr);
    assert(inherited_device_state.freed == 2);
    destroy_device_api(inherited_device, &inherited_device_allocator);
    assert(inherited_device_state.freed == 3);

    VkDevice instance_inherited_device{};
    assert(create_device_api(inherited_physical, &device_info, nullptr,
        &instance_inherited_device) == VK_SUCCESS && instance_inherited_device);
    inherited_create = reinterpret_cast<PFN_vkCreatePipelineCache>(
        gdpa(instance_inherited_device, "vkCreatePipelineCache"));
    inherited_destroy = reinterpret_cast<PFN_vkDestroyPipelineCache>(
        gdpa(instance_inherited_device, "vkDestroyPipelineCache"));
    const UINT cache_allocations_before = instance_allocator_state.allocated;
    const UINT cache_frees_before = instance_allocator_state.freed;
    const UINT cache_scope_before = instance_allocator_state.cache_scope_allocated;
    VkPipelineCache instance_inherited_cache{};
    assert(inherited_create(instance_inherited_device, &inherited_info, nullptr,
        &instance_inherited_cache) == VK_SUCCESS && instance_inherited_cache);
    assert(instance_allocator_state.allocated == cache_allocations_before + 2 &&
        instance_allocator_state.freed == cache_frees_before &&
        instance_allocator_state.cache_scope_allocated == cache_scope_before + 2);
    inherited_destroy(instance_inherited_device, instance_inherited_cache, nullptr);
    assert(instance_allocator_state.freed == cache_frees_before + 2);
    destroy_device_api(instance_inherited_device, nullptr);
    destroy_instance_api(inherited_instance, &instance_allocator);
    assert(instance_allocator_state.freed == instance_allocator_state.allocated &&
        instance_allocator_state.freed == discovery_allocations + 2 &&
        discovery_frees == 0);

    std::puts("PASS Vulkan pipeline caches: cache-scope allocation, explicit/device/instance allocator precedence, compatible cache data, short reads, merge size, OOM and teardown");
}

static void test_public_pipeline_layouts(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *),
    VkInstance instance, VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gipa(instance, "vkGetPhysicalDeviceProperties"));
    assert(get_properties);
    VkPhysicalDeviceProperties properties{};
    get_properties(physical, &properties);
    assert(properties.apiVersion == VK_API_VERSION_1_0 &&
        properties.limits.maxBoundDescriptorSets == 4 &&
        properties.limits.maxPushConstantsSize == 128 &&
        properties.limits.maxPerStageResources == 64);

    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
    assert(!gdpa(device, "vkGetDescriptorSetLayoutSupport") &&
        !gdpa(device, "vkGetDescriptorSetLayoutSupportKHR"));
    assert(!gdpa(device, "vkGetDescriptorSetLayoutSizeEXT") &&
        !gdpa(device, "vkGetDescriptorSetLayoutBindingOffsetEXT") &&
        !gipa(instance, "vkGetDescriptorSetLayoutSizeEXT") &&
        !gipa(instance, "vkGetDescriptorSetLayoutBindingOffsetEXT"));
    const char *maintenance3_extensions[] = { VK_KHR_MAINTENANCE3_EXTENSION_NAME };
    VkDeviceCreateInfo maintenance3_info = device_info;
    maintenance3_info.enabledExtensionCount = 1;
    maintenance3_info.ppEnabledExtensionNames = maintenance3_extensions;
    VkDevice maintenance3_device{};
    assert(create_device_api(physical, &maintenance3_info, nullptr, &maintenance3_device) == VK_SUCCESS);
    auto support = reinterpret_cast<PFN_vkGetDescriptorSetLayoutSupportKHR>(
        gdpa(maintenance3_device, "vkGetDescriptorSetLayoutSupportKHR"));
    assert(support && !gdpa(maintenance3_device, "vkGetDescriptorSetLayoutSupport"));
    assert(gipa(instance, "vkGetDescriptorSetLayoutSupportKHR") ==
        gdpa(maintenance3_device, "vkGetDescriptorSetLayoutSupportKHR"));
    assert(!gipa(instance, "vkGetDescriptorSetLayoutSupport"));
    auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
    VkPhysicalDeviceMaintenance3Properties maintenance_properties{};
    maintenance_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES;
    VkPhysicalDeviceProperties2 properties2_info{};
    properties2_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2_info.pNext = &maintenance_properties;
    assert(properties2);
    properties2(physical, &properties2_info);
    assert(maintenance_properties.maxPerSetDescriptors == 1024 &&
        maintenance_properties.maxMemoryAllocationSize == (1ull << 30));
    auto fixture_create = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
        gdpa(maintenance3_device, "vkCreateDescriptorSetLayout"));
    auto fixture_destroy = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
        gdpa(maintenance3_device, "vkDestroyDescriptorSetLayout"));
    VkDescriptorSetLayoutBinding query_binding{};
    query_binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    query_binding.descriptorCount = 1024;
    query_binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo query_info{};
    query_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    query_info.bindingCount = 1;
    query_info.pBindings = &query_binding;
    VkDescriptorSetLayoutSupport query_result{};
    query_result.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT;
    support(maintenance3_device, &query_info, &query_result);
    assert(query_result.supported);
    VkDescriptorSetLayout query_layout{};
    assert(fixture_create(maintenance3_device, &query_info, nullptr, &query_layout) == VK_SUCCESS);
    fixture_destroy(maintenance3_device, query_layout, nullptr);
    query_layout = VK_NULL_HANDLE;
    query_binding.descriptorCount = 1025;
    support(maintenance3_device, &query_info, &query_result);
    // Above the advertised guarantee, the implementation can choose support.
    if (query_result.supported) {
        assert(fixture_create(maintenance3_device, &query_info, nullptr,
            &query_layout) == VK_SUCCESS && query_layout);
        fixture_destroy(maintenance3_device, query_layout, nullptr);
        query_layout = VK_NULL_HANDLE;
    }
    query_binding.descriptorCount = 1024;
    query_info.pBindings = nullptr;
    query_result.supported = VK_TRUE;
    support(maintenance3_device, &query_info, &query_result);
    assert(!query_result.supported);
    query_info.pBindings = &query_binding;
    VkDescriptorSetLayoutBinding duplicate[] = {query_binding, query_binding};
    query_info.bindingCount = 2;
    query_info.pBindings = duplicate;
    support(maintenance3_device, &query_info, &query_result);
    assert(!query_result.supported);
    assert(fixture_create(maintenance3_device, &query_info, nullptr, &query_layout) == VK_ERROR_VALIDATION_FAILED);
    destroy_device_api(maintenance3_device, nullptr);
    const auto create_set_layout = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
        gdpa(device, "vkCreateDescriptorSetLayout"));
    const auto destroy_set_layout = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
        gdpa(device, "vkDestroyDescriptorSetLayout"));
    const auto create_pipeline_layout = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        gdpa(device, "vkCreatePipelineLayout"));
    const auto destroy_pipeline_layout = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        gdpa(device, "vkDestroyPipelineLayout"));
    assert(create_set_layout && destroy_set_layout && create_pipeline_layout &&
        destroy_pipeline_layout);
    const char *names[] = {"vkCreateDescriptorSetLayout", "vkDestroyDescriptorSetLayout",
        "vkCreatePipelineLayout", "vkDestroyPipelineLayout"};
    for (const char *name : names) assert(gipa(instance, name) == gdpa(device, name));

    // Concrete prerequisite for descriptor-buffer queries: stable byte offsets
    // from explicit encoded sizes, with sparse bindings and zero-count entries.
    VkDescriptorSetLayoutBinding layout_bindings[3]{};
    layout_bindings[0].binding = 1;
    layout_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    layout_bindings[0].descriptorCount = 2;
    layout_bindings[1].binding = 7;
    layout_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    layout_bindings[1].descriptorCount = 0;
    layout_bindings[2].binding = 42;
    layout_bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    layout_bindings[2].descriptorCount = 3;
    for (auto &item : layout_bindings) item.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo buffer_layout_info{};
    buffer_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    buffer_layout_info.bindingCount = 3;
    buffer_layout_info.pBindings = layout_bindings;
    VkDescriptorSetLayout buffer_layout{};
    assert(create_set_layout(device, &buffer_layout_info, nullptr, &buffer_layout) == VK_SUCCESS);
    VkDeviceSize encoded_sizes[VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT + 1]{};
    encoded_sizes[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] = 16;
    encoded_sizes[VK_DESCRIPTOR_TYPE_STORAGE_BUFFER] = 16;
    encoded_sizes[VK_DESCRIPTOR_TYPE_SAMPLER] = 8;
    VkDeviceSize layout_size = 0, binding_offset = 0;
    assert(osvgpu_vulkan_fixture_descriptor_buffer_layout(buffer_layout, encoded_sizes,
        &layout_size, 1, &binding_offset) && layout_size == 80 && binding_offset == 0);
    assert(osvgpu_vulkan_fixture_descriptor_buffer_layout(buffer_layout, encoded_sizes,
        &layout_size, 7, &binding_offset) && layout_size == 80 && binding_offset == 32);
    assert(osvgpu_vulkan_fixture_descriptor_buffer_layout(buffer_layout, encoded_sizes,
        &layout_size, 42, &binding_offset) && layout_size == 80 && binding_offset == 32);
    encoded_sizes[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] = UINT64_MAX;
    assert(!osvgpu_vulkan_fixture_descriptor_buffer_layout(buffer_layout, encoded_sizes,
        &layout_size, 1, &binding_offset));
    std::puts("PASS descriptor-buffer layout prerequisite: sparse bindings 1/7/42, zero count, size 80, offsets 0/32/32 and overflow rejection");
    destroy_set_layout(device, buffer_layout, nullptr);
    layout_bindings[1].descriptorCount = 2;
    encoded_sizes[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] = 16;
    assert(create_set_layout(device, &buffer_layout_info, nullptr, &buffer_layout) == VK_SUCCESS);
    const auto sampler_stride = osvgpu_vulkan_fixture_sampler_descriptor_size();
    assert(osvgpu_vulkan_fixture_descriptor_buffer_layout(buffer_layout, encoded_sizes,
        &layout_size, 7, &binding_offset) && binding_offset == 32);
    assert(osvgpu_vulkan_fixture_descriptor_buffer_layout(buffer_layout, encoded_sizes,
        &layout_size, 42, &binding_offset) && binding_offset == 32 + 2 * sampler_stride &&
        layout_size == 80 + 2 * sampler_stride);
    destroy_set_layout(device, buffer_layout, nullptr);


    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 2;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    binding.descriptorCount = 3;
    binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo set_info{};
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;

    VkDescriptorSetLayout rejected = reinterpret_cast<VkDescriptorSetLayout>(
        static_cast<uintptr_t>(1));
    assert(create_set_layout(device, &set_info, nullptr, nullptr) ==
        VK_ERROR_VALIDATION_FAILED);
    VkDescriptorSetLayoutCreateInfo invalid_set = set_info;
    invalid_set.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    invalid_set = set_info;
    invalid_set.pNext = &invalid_set;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    invalid_set = set_info;
    invalid_set.flags = 2;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    invalid_set = set_info;
    invalid_set.pBindings = nullptr;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    VkDescriptorSetLayoutBinding duplicate_bindings[] = {binding, binding};
    invalid_set = set_info;
    invalid_set.bindingCount = 2;
    invalid_set.pBindings = duplicate_bindings;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    VkDescriptorSetLayoutBinding immutable = binding;
    VkSampler sampler = reinterpret_cast<VkSampler>(static_cast<uintptr_t>(1));
    immutable.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    immutable.pImmutableSamplers = &sampler;
    invalid_set = set_info;
    invalid_set.pBindings = &immutable;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    VkDescriptorSetLayoutBinding ignored_sampler_member = binding;
    ignored_sampler_member.pImmutableSamplers = &sampler;
    invalid_set = set_info;
    invalid_set.pBindings = &ignored_sampler_member;
    VkDescriptorSetLayout ignored_sampler_layout{};
    assert(create_set_layout(device, &invalid_set, nullptr, &ignored_sampler_layout) ==
        VK_SUCCESS && ignored_sampler_layout);
    destroy_set_layout(device, ignored_sampler_layout, nullptr);

    VkDescriptorSetLayoutBinding unknown_stage_binding = binding;
    unknown_stage_binding.stageFlags = 0x40;
    invalid_set = set_info;
    invalid_set.pBindings = &unknown_stage_binding;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    VkDescriptorSetLayoutBinding all_stage_binding = binding;
    all_stage_binding.stageFlags = VK_SHADER_STAGE_ALL;
    invalid_set = set_info;
    invalid_set.pBindings = &all_stage_binding;
    VkDescriptorSetLayout all_stage_layout{};
    assert(create_set_layout(device, &invalid_set, nullptr, &all_stage_layout) ==
        VK_SUCCESS && all_stage_layout);
    destroy_set_layout(device, all_stage_layout, nullptr);
    VkDescriptorSetLayoutBinding input_attachment = binding;
    input_attachment.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    input_attachment.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    invalid_set = set_info;
    invalid_set.pBindings = &input_attachment;
    assert(create_set_layout(device, &invalid_set, nullptr, &rejected) ==
        VK_ERROR_VALIDATION_FAILED && !rejected);
    input_attachment.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    invalid_set.pBindings = &input_attachment;
    VkDescriptorSetLayout input_attachment_layout{};
    assert(create_set_layout(device, &invalid_set, nullptr, &input_attachment_layout) ==
        VK_SUCCESS && input_attachment_layout);
    destroy_set_layout(device, input_attachment_layout, nullptr);

    device_allocator_state set_allocator_state{};
    VkAllocationCallbacks set_allocator{};
    set_allocator.pUserData = &set_allocator_state;
    set_allocator.pfnAllocation = device_allocate;
    set_allocator.pfnReallocation = device_reallocate;
    set_allocator.pfnFree = device_free;
    fail_device_allocation = true;
    assert(create_set_layout(device, &set_info, &set_allocator, &rejected) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !rejected &&
        set_allocator_state.allocated == 1 && set_allocator_state.freed == 0);
    fail_device_allocation = false;
    device_allocation_fail_countdown = 1;
    assert(create_set_layout(device, &set_info, &set_allocator, &rejected) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !rejected &&
        set_allocator_state.allocated == 3 && set_allocator_state.freed == 1);
    device_allocation_fail_countdown = -1;
    VkDescriptorSetLayout set_layout{};
    assert(create_set_layout(device, &set_info, &set_allocator, &set_layout) ==
        VK_SUCCESS && set_layout && set_allocator_state.allocated == 5);

    // Stress distinct descriptor- and pipeline-layout registry operations in
    // parallel while pipeline layouts snapshot a stable input layout.
    HANDLE layout_start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(layout_start);
    layout_registry_thread_args layout_threads[3]{};
    HANDLE layout_workers[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        auto &args = layout_threads[i];
        args.device = device;
        args.stable_layout = set_layout;
        args.create_set_layout = create_set_layout;
        args.destroy_set_layout = destroy_set_layout;
        args.create_pipeline_layout = create_pipeline_layout;
        args.destroy_pipeline_layout = destroy_pipeline_layout;
        args.start = layout_start;
        args.pipeline = i != 0;
        layout_workers[i] = CreateThread(nullptr, 0, layout_registry_thread, &args,
            0, nullptr);
        assert(layout_workers[i]);
    }
    assert(SetEvent(layout_start));
    assert(WaitForMultipleObjects(3, layout_workers, TRUE, 30000) == WAIT_OBJECT_0);
    for (unsigned i = 0; i < 3; ++i) {
        assert(layout_threads[i].failures == 0);
        CloseHandle(layout_workers[i]);
    }
    CloseHandle(layout_start);

    VkPushConstantRange ranges[] = {
        {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16},
        {VK_SHADER_STAGE_VERTEX_BIT, 8, 8}
    };
    VkPipelineLayoutCreateInfo pipeline_info{};
    pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipeline_info.setLayoutCount = 1;
    pipeline_info.pSetLayouts = &set_layout;
    pipeline_info.pushConstantRangeCount = 2;
    pipeline_info.pPushConstantRanges = ranges;
    VkPipelineLayout rejected_pipeline = reinterpret_cast<VkPipelineLayout>(
        static_cast<uintptr_t>(1));
    assert(create_pipeline_layout(device, &pipeline_info, nullptr, nullptr) ==
        VK_ERROR_VALIDATION_FAILED);
    VkPipelineLayoutCreateInfo invalid_pipeline = pipeline_info;
    invalid_pipeline.pNext = &invalid_pipeline;
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr, &rejected_pipeline) ==
        VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    invalid_pipeline = pipeline_info;
    invalid_pipeline.flags = 1;
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr, &rejected_pipeline) ==
        VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    VkPushConstantRange overlapping[] = {
        {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16},
        {VK_SHADER_STAGE_COMPUTE_BIT, 8, 8}
    };
    invalid_pipeline = pipeline_info;
    invalid_pipeline.pPushConstantRanges = overlapping;
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr, &rejected_pipeline) ==
        VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    VkPushConstantRange disjoint_same_stage[] = {
        {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4},
        {VK_SHADER_STAGE_COMPUTE_BIT, 16, 4}
    };
    invalid_pipeline = pipeline_info;
    invalid_pipeline.pPushConstantRanges = disjoint_same_stage;
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr, &rejected_pipeline) ==
        VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    VkPushConstantRange all_stage_range{VK_SHADER_STAGE_ALL, 0, 4};
    invalid_pipeline = pipeline_info;
    invalid_pipeline.pushConstantRangeCount = 1;
    invalid_pipeline.pPushConstantRanges = &all_stage_range;
    VkPipelineLayout all_stage_pipeline{};
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr,
        &all_stage_pipeline) == VK_SUCCESS && all_stage_pipeline);
    destroy_pipeline_layout(device, all_stage_pipeline, nullptr);
    VkPushConstantRange too_large{VK_SHADER_STAGE_COMPUTE_BIT, 124, 8};
    invalid_pipeline = pipeline_info;
    invalid_pipeline.pushConstantRangeCount = 1;
    invalid_pipeline.pPushConstantRanges = &too_large;
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr, &rejected_pipeline) ==
        VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    VkDescriptorSetLayout empty_sets[5]{};
    invalid_pipeline = {};
    invalid_pipeline.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    invalid_pipeline.setLayoutCount = 5;
    invalid_pipeline.pSetLayouts = empty_sets;
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr, &rejected_pipeline) ==
        VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    VkPipelineLayout empty_pipeline{};
    VkPipelineLayoutCreateInfo empty_pipeline_info{};
    empty_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    empty_pipeline_info.setLayoutCount = 1;
    empty_pipeline_info.pSetLayouts = empty_sets;
    assert(create_pipeline_layout(device, &empty_pipeline_info, nullptr,
        &empty_pipeline) == VK_SUCCESS && empty_pipeline);
    destroy_pipeline_layout(device, empty_pipeline, nullptr);

    VkDescriptorSetLayoutBinding large_binding = binding;
    large_binding.descriptorCount = 40;
    VkDescriptorSetLayoutCreateInfo large_set_info = set_info;
    large_set_info.pBindings = &large_binding;
    VkDescriptorSetLayout large_sets[2]{};
    assert(create_set_layout(device, &large_set_info, nullptr, &large_sets[0]) == VK_SUCCESS &&
        create_set_layout(device, &large_set_info, nullptr, &large_sets[1]) == VK_SUCCESS);
    invalid_pipeline = {};
    invalid_pipeline.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    invalid_pipeline.setLayoutCount = 2;
    invalid_pipeline.pSetLayouts = large_sets;
    assert(create_pipeline_layout(device, &invalid_pipeline, nullptr, &rejected_pipeline) ==
        VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    destroy_set_layout(device, large_sets[0], nullptr);
    destroy_set_layout(device, large_sets[1], nullptr);

    VkDescriptorSetLayoutBinding aggregate_bindings[2]{};
    aggregate_bindings[0].binding = 0;
    aggregate_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    aggregate_bindings[0].descriptorCount = 64;
    aggregate_bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    aggregate_bindings[1].binding = 1;
    aggregate_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    aggregate_bindings[1].descriptorCount = 64;
    aggregate_bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo aggregate_info = set_info;
    aggregate_info.bindingCount = 2;
    aggregate_info.pBindings = aggregate_bindings;
    VkDescriptorSetLayout aggregate_set{};
    assert(create_set_layout(device, &aggregate_info, nullptr, &aggregate_set) ==
        VK_SUCCESS && aggregate_set);
    VkPipelineLayoutCreateInfo aggregate_pipeline_info{};
    aggregate_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    aggregate_pipeline_info.setLayoutCount = 1;
    aggregate_pipeline_info.pSetLayouts = &aggregate_set;
    VkPipelineLayout aggregate_pipeline{};
    assert(create_pipeline_layout(device, &aggregate_pipeline_info, nullptr,
        &aggregate_pipeline) == VK_SUCCESS && aggregate_pipeline);
    destroy_set_layout(device, aggregate_set, nullptr);
    destroy_pipeline_layout(device, aggregate_pipeline, nullptr);

    // Static and dynamic uniform buffers both count against the set total;
    // dynamic buffers also count against the dynamic subset limit.
    VkDescriptorSetLayoutBinding uniform_kinds[2]{};
    uniform_kinds[0].binding = 0;
    uniform_kinds[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uniform_kinds[0].descriptorCount = 32;
    uniform_kinds[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    uniform_kinds[1].binding = 1;
    uniform_kinds[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    uniform_kinds[1].descriptorCount = 32;
    uniform_kinds[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo kinds_info = set_info;
    kinds_info.bindingCount = 2;
    kinds_info.pBindings = uniform_kinds;
    VkDescriptorSetLayout uniform_kinds_layout{};
    assert(create_set_layout(device, &kinds_info, nullptr, &uniform_kinds_layout) ==
        VK_SUCCESS && uniform_kinds_layout);
    VkPipelineLayoutCreateInfo kinds_pipeline_info{};
    kinds_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    kinds_pipeline_info.setLayoutCount = 1;
    kinds_pipeline_info.pSetLayouts = &uniform_kinds_layout;
    VkPipelineLayout uniform_kinds_pipeline{};
    assert(create_pipeline_layout(device, &kinds_pipeline_info, nullptr,
        &uniform_kinds_pipeline) == VK_SUCCESS && uniform_kinds_pipeline);
    destroy_set_layout(device, uniform_kinds_layout, nullptr);
    destroy_pipeline_layout(device, uniform_kinds_pipeline, nullptr);

    // The dynamic limit is a subset cap. A dynamic-only exact-limit layout is
    // valid, while adding one static descriptor overflows the combined limit
    // even though the descriptors are visible to different stages.
    VkDescriptorSetLayoutBinding dynamic_uniform_exact = uniform_kinds[1];
    dynamic_uniform_exact.descriptorCount = 64;
    kinds_info.bindingCount = 1;
    kinds_info.pBindings = &dynamic_uniform_exact;
    VkDescriptorSetLayout dynamic_uniform_layout{};
    assert(create_set_layout(device, &kinds_info, nullptr, &dynamic_uniform_layout) ==
        VK_SUCCESS && dynamic_uniform_layout);
    kinds_pipeline_info.pSetLayouts = &dynamic_uniform_layout;
    VkPipelineLayout dynamic_uniform_pipeline{};
    assert(create_pipeline_layout(device, &kinds_pipeline_info, nullptr,
        &dynamic_uniform_pipeline) == VK_SUCCESS && dynamic_uniform_pipeline);
    destroy_set_layout(device, dynamic_uniform_layout, nullptr);
    destroy_pipeline_layout(device, dynamic_uniform_pipeline, nullptr);
    uniform_kinds[0].descriptorCount = 1;
    uniform_kinds[1].descriptorCount = 64;
    kinds_info.bindingCount = 2;
    kinds_info.pBindings = uniform_kinds;
    VkDescriptorSetLayout uniform_overflow_layout{};
    assert(create_set_layout(device, &kinds_info, nullptr, &uniform_overflow_layout) ==
        VK_SUCCESS && uniform_overflow_layout);
    kinds_pipeline_info.pSetLayouts = &uniform_overflow_layout;
    VkPipelineLayout rejected_combined_total = reinterpret_cast<VkPipelineLayout>(
        static_cast<uintptr_t>(1));
    assert(create_pipeline_layout(device, &kinds_pipeline_info, nullptr,
        &rejected_combined_total) == VK_ERROR_VALIDATION_FAILED &&
        !rejected_combined_total);
    destroy_set_layout(device, uniform_overflow_layout, nullptr);

    VkDescriptorSetLayoutBinding storage_kinds[2]{};
    storage_kinds[0].binding = 0;
    storage_kinds[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    storage_kinds[0].descriptorCount = 32;
    storage_kinds[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    storage_kinds[1].binding = 1;
    storage_kinds[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
    storage_kinds[1].descriptorCount = 32;
    storage_kinds[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    kinds_info.pBindings = storage_kinds;
    VkDescriptorSetLayout storage_kinds_layout{};
    assert(create_set_layout(device, &kinds_info, nullptr, &storage_kinds_layout) ==
        VK_SUCCESS && storage_kinds_layout);
    kinds_pipeline_info.pSetLayouts = &storage_kinds_layout;
    VkPipelineLayout storage_kinds_pipeline{};
    assert(create_pipeline_layout(device, &kinds_pipeline_info, nullptr,
        &storage_kinds_pipeline) == VK_SUCCESS && storage_kinds_pipeline);
    destroy_set_layout(device, storage_kinds_layout, nullptr);
    destroy_pipeline_layout(device, storage_kinds_pipeline, nullptr);

    VkDescriptorSetLayoutBinding dynamic_storage_exact = storage_kinds[1];
    dynamic_storage_exact.descriptorCount = 64;
    kinds_info.bindingCount = 1;
    kinds_info.pBindings = &dynamic_storage_exact;
    VkDescriptorSetLayout dynamic_storage_layout{};
    assert(create_set_layout(device, &kinds_info, nullptr, &dynamic_storage_layout) ==
        VK_SUCCESS && dynamic_storage_layout);
    kinds_pipeline_info.pSetLayouts = &dynamic_storage_layout;
    VkPipelineLayout dynamic_storage_pipeline{};
    assert(create_pipeline_layout(device, &kinds_pipeline_info, nullptr,
        &dynamic_storage_pipeline) == VK_SUCCESS && dynamic_storage_pipeline);
    destroy_set_layout(device, dynamic_storage_layout, nullptr);
    destroy_pipeline_layout(device, dynamic_storage_pipeline, nullptr);
    storage_kinds[0].descriptorCount = 1;
    storage_kinds[1].descriptorCount = 64;
    kinds_info.bindingCount = 2;
    kinds_info.pBindings = storage_kinds;
    VkDescriptorSetLayout storage_overflow_layout{};
    assert(create_set_layout(device, &kinds_info, nullptr, &storage_overflow_layout) ==
        VK_SUCCESS && storage_overflow_layout);
    kinds_pipeline_info.pSetLayouts = &storage_overflow_layout;
    rejected_combined_total = reinterpret_cast<VkPipelineLayout>(static_cast<uintptr_t>(1));
    assert(create_pipeline_layout(device, &kinds_pipeline_info, nullptr,
        &rejected_combined_total) == VK_ERROR_VALIDATION_FAILED &&
        !rejected_combined_total);
    destroy_set_layout(device, storage_overflow_layout, nullptr);

    // Sampler-only descriptors do not count toward maxPerStageResources.
    VkDescriptorSetLayoutBinding sampler_and_buffer[2]{};
    sampler_and_buffer[0].binding = 0;
    sampler_and_buffer[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    sampler_and_buffer[0].descriptorCount = 64;
    sampler_and_buffer[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    sampler_and_buffer[1].binding = 1;
    sampler_and_buffer[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    sampler_and_buffer[1].descriptorCount = 1;
    sampler_and_buffer[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    kinds_info.pBindings = sampler_and_buffer;
    VkDescriptorSetLayout sampler_resource_layout{};
    assert(create_set_layout(device, &kinds_info, nullptr, &sampler_resource_layout) ==
        VK_SUCCESS && sampler_resource_layout);
    kinds_pipeline_info.pSetLayouts = &sampler_resource_layout;
    VkPipelineLayout sampler_resource_pipeline{};
    assert(create_pipeline_layout(device, &kinds_pipeline_info, nullptr,
        &sampler_resource_pipeline) == VK_SUCCESS && sampler_resource_pipeline);
    destroy_set_layout(device, sampler_resource_layout, nullptr);
    destroy_pipeline_layout(device, sampler_resource_pipeline, nullptr);

    VkDevice other_device{};
    assert(create_device_api(physical, &device_info, nullptr, &other_device) == VK_SUCCESS &&
        other_device);
    const auto other_create_pipeline = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        gdpa(other_device, "vkCreatePipelineLayout"));
    assert(other_create_pipeline && other_create_pipeline(other_device, &pipeline_info,
        nullptr, &rejected_pipeline) == VK_ERROR_VALIDATION_FAILED && !rejected_pipeline);
    destroy_device_api(other_device, nullptr);

    device_allocator_state pipeline_allocator_state{};
    VkAllocationCallbacks pipeline_allocator{};
    pipeline_allocator.pUserData = &pipeline_allocator_state;
    pipeline_allocator.pfnAllocation = device_allocate;
    pipeline_allocator.pfnReallocation = device_reallocate;
    pipeline_allocator.pfnFree = device_free;
    device_allocation_fail_countdown = 3;
    assert(create_pipeline_layout(device, &pipeline_info, &pipeline_allocator,
        &rejected_pipeline) == VK_ERROR_OUT_OF_HOST_MEMORY && !rejected_pipeline &&
        pipeline_allocator_state.allocated == 4 && pipeline_allocator_state.freed == 3);
    device_allocation_fail_countdown = -1;
    VkPipelineLayout pipeline_layout{};
    assert(create_pipeline_layout(device, &pipeline_info, &pipeline_allocator,
        &pipeline_layout) == VK_SUCCESS && pipeline_layout &&
        pipeline_allocator_state.allocated == 8);
    VkDescriptorSetLayoutBinding copied_binding = binding;
    assert(osvgpu_vulkan_fixture_pipeline_layout_state(device, pipeline_layout, 1,
        &copied_binding, 2, ranges));

    const auto create_command_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(device, "vkCreateCommandPool"));
    const auto destroy_command_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(
        gdpa(device, "vkDestroyCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(device, "vkAllocateCommandBuffers"));
    const auto free_commands = reinterpret_cast<PFN_vkFreeCommandBuffers>(
        gdpa(device, "vkFreeCommandBuffers"));
    const auto begin_command = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        gdpa(device, "vkBeginCommandBuffer"));
    const auto end_command = reinterpret_cast<PFN_vkEndCommandBuffer>(
        gdpa(device, "vkEndCommandBuffer"));
    const auto reset_command = reinterpret_cast<PFN_vkResetCommandBuffer>(
        gdpa(device, "vkResetCommandBuffer"));
    const auto push_constants = reinterpret_cast<PFN_vkCmdPushConstants>(
        gdpa(device, "vkCmdPushConstants"));
    assert(create_command_pool && destroy_command_pool && allocate_commands &&
        free_commands && begin_command && end_command && reset_command && push_constants &&
        gipa(instance, "vkCmdPushConstants") == gdpa(device, "vkCmdPushConstants"));
    VkCommandPoolCreateInfo push_pool_info{};
    push_pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    push_pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    push_pool_info.queueFamilyIndex = 0;
    VkCommandPool push_pool{};
    assert(create_command_pool(device, &push_pool_info, nullptr, &push_pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo push_alloc{};
    push_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    push_alloc.commandPool = push_pool;
    push_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    push_alloc.commandBufferCount = 1;
    VkCommandBuffer push_command{};
    assert(allocate_commands(device, &push_alloc, &push_command) == VK_SUCCESS);
    VkCommandBufferBeginInfo push_begin{};
    push_begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    uint8_t compute_values[16], vertex_values[8];
    VkPipelineLayoutCreateInfo compatible_push_info{};
    compatible_push_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    compatible_push_info.pushConstantRangeCount = 2;
    compatible_push_info.pPushConstantRanges = ranges;
    VkPipelineLayout compatible_push_layout{};
    assert(create_pipeline_layout(device, &compatible_push_info, nullptr,
        &compatible_push_layout) == VK_SUCCESS);
    for (uint32_t i = 0; i < sizeof(compute_values); ++i)
        compute_values[i] = static_cast<uint8_t>(0x30 + i);
    for (uint32_t i = 0; i < sizeof(vertex_values); ++i)
        vertex_values[i] = static_cast<uint8_t>(0x70 + i);
    assert(begin_command(push_command, &push_begin) == VK_SUCCESS);
    push_constants(push_command, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
        0, 8, compute_values);
    push_constants(push_command, compatible_push_layout,
        VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT,
        8, sizeof(vertex_values), vertex_values);
    std::memset(compute_values, 0, sizeof(compute_values));
    assert(end_command(push_command) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_execute_push_constants(push_command));
    uint8_t observed_compute[16]{}, observed_vertex[8]{};
    assert(osvgpu_vulkan_fixture_push_constant_state(push_command,
        VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(observed_compute), observed_compute));
    assert(osvgpu_vulkan_fixture_push_constant_state(push_command,
        VK_SHADER_STAGE_VERTEX_BIT, 8, sizeof(observed_vertex), observed_vertex));
    for (uint32_t i = 0; i < sizeof(observed_compute); ++i)
        assert(observed_compute[i] == static_cast<uint8_t>(i < 8 ? 0x30 + i : 0x70 + i - 8));
    for (uint32_t i = 0; i < sizeof(observed_vertex); ++i)
        assert(observed_vertex[i] == static_cast<uint8_t>(0x70 + i));
    assert(reset_command(push_command, 0) == VK_SUCCESS);
    assert(!osvgpu_vulkan_fixture_push_constant_state(push_command,
        VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, observed_compute));
    assert(begin_command(push_command, &push_begin) == VK_SUCCESS);
    push_constants(push_command, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4,
        vertex_values); // outside this layout's vertex range
    assert(end_command(push_command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command(push_command, 0) == VK_SUCCESS);
    auto expect_rejected_push = [&](VkPipelineLayout use_layout,
        VkShaderStageFlags use_stages, uint32_t use_offset, uint32_t use_size) {
        assert(begin_command(push_command, &push_begin) == VK_SUCCESS);
        push_constants(push_command, use_layout, use_stages, use_offset, use_size,
            vertex_values);
        assert(end_command(push_command) == VK_ERROR_INITIALIZATION_FAILED);
        assert(reset_command(push_command, 0) == VK_SUCCESS);
    };
    expect_rejected_push(pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 8, 4);
    expect_rejected_push(pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 8, 4);
    expect_rejected_push(pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 9, 4);
    expect_rejected_push(pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 8, 3);
    expect_rejected_push(pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 8, 0);
    expect_rejected_push(pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 8, 4);
    assert(!gdpa(device, "vkCmdPushConstants2") &&
        !gdpa(device, "vkCmdPushConstants2KHR") &&
        !gipa(instance, "vkCmdPushConstants2") &&
        !gipa(instance, "vkCmdPushConstants2KHR"));
    VkPushConstantsInfo constants2{};
    constants2.sType = VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO;
    constants2.layout = compatible_push_layout;
    constants2.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    constants2.offset = 8;
    constants2.size = sizeof(vertex_values);
    constants2.pValues = vertex_values;
    for (unsigned adapter = 0; adapter < 2; ++adapter) {
        for (uint32_t i = 0; i < sizeof(vertex_values); ++i)
            vertex_values[i] = static_cast<uint8_t>(0x70 + adapter * 0x30 + i);
        assert(begin_command(push_command, &push_begin) == VK_SUCCESS);
        if (adapter) osvgpu_vulkan_test_push_constants2_core(push_command, &constants2);
        else osvgpu_vulkan_test_push_constants2_khr(push_command, &constants2);
        std::memset(vertex_values, 0, sizeof(vertex_values));
        assert(end_command(push_command) == VK_SUCCESS);
        assert(osvgpu_vulkan_fixture_execute_push_constants(push_command));
        uint8_t observed_constants2[8]{};
        for (VkShaderStageFlagBits stage : { VK_SHADER_STAGE_COMPUTE_BIT,
                VK_SHADER_STAGE_VERTEX_BIT }) {
            assert(osvgpu_vulkan_fixture_push_constant_state(push_command,
                stage, 8, sizeof(observed_constants2), observed_constants2));
            for (uint32_t i = 0; i < sizeof(observed_constants2); ++i)
                assert(observed_constants2[i] == static_cast<uint8_t>(0x70 + adapter * 0x30 + i));
        }
        assert(reset_command(push_command, 0) == VK_SUCCESS);
    }
    // Use pool callbacks to fail each actual recorder allocation and account for rollback.
    for (unsigned adapter = 0; adapter < 2; ++adapter) {
        for (unsigned failure = 0; failure < 2; ++failure) {
            shader_module_allocator_state state{};
            state.fail_at = UINT32_MAX;
            VkAllocationCallbacks allocator{};
            allocator.pUserData = &state;
            allocator.pfnAllocation = shader_module_allocate;
            allocator.pfnReallocation = shader_module_reallocate;
            allocator.pfnFree = shader_module_free;
            VkCommandPool oom_pool{};
            assert(create_command_pool(device, &push_pool_info, &allocator, &oom_pool) == VK_SUCCESS);
            VkCommandBufferAllocateInfo oom_alloc = push_alloc;
            oom_alloc.commandPool = oom_pool;
            VkCommandBuffer oom_command{};
            assert(allocate_commands(device, &oom_alloc, &oom_command) == VK_SUCCESS);
            assert(begin_command(oom_command, &push_begin) == VK_SUCCESS);
            const uint32_t allocations_before = state.allocation_count;
            const uint32_t frees_before = state.free_count;
            state.fail_at = allocations_before + failure;
            if (adapter) osvgpu_vulkan_test_push_constants2_core(oom_command, &constants2);
            else osvgpu_vulkan_test_push_constants2_khr(oom_command, &constants2);
            assert(end_command(oom_command) == VK_ERROR_OUT_OF_HOST_MEMORY);
            assert(state.allocation_count == allocations_before + failure + 1);
            assert(state.free_count == frees_before + failure);
            assert(reset_command(oom_command, 0) == VK_SUCCESS);
            assert(state.free_count == frees_before + failure);
            free_commands(device, oom_pool, 1, &oom_command);
            destroy_command_pool(device, oom_pool, &allocator);
            assert_shader_module_allocations_released(state);
        }
    }
    auto expect_rejected_constants2 = [&](VkPushConstantsInfo use_info,
        bool use_core = false) {
        assert(begin_command(push_command, &push_begin) == VK_SUCCESS);
        if (use_core) osvgpu_vulkan_test_push_constants2_core(push_command, &use_info);
        else osvgpu_vulkan_test_push_constants2_khr(push_command, &use_info);
        assert(end_command(push_command) == VK_ERROR_INITIALIZATION_FAILED);
        assert(reset_command(push_command, 0) == VK_SUCCESS);
    };
    VkPushConstantsInfo invalid_constants2 = constants2;
    invalid_constants2.offset = 8;
    invalid_constants2.sType = VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO;
    expect_rejected_constants2(invalid_constants2);
    invalid_constants2 = constants2;
    invalid_constants2.offset = 8;
    invalid_constants2.pNext = &push_begin;
    expect_rejected_constants2(invalid_constants2, true);
    invalid_constants2 = constants2;
    invalid_constants2.layout = VK_NULL_HANDLE;
    expect_rejected_constants2(invalid_constants2);
    invalid_constants2 = constants2;
    invalid_constants2.stageFlags = 0;
    expect_rejected_constants2(invalid_constants2, true);
    invalid_constants2 = constants2;
    invalid_constants2.offset = 128;
    expect_rejected_constants2(invalid_constants2);
    invalid_constants2 = constants2;
    invalid_constants2.offset = 8;
    invalid_constants2.size = 0;
    expect_rejected_constants2(invalid_constants2, true);
    destroy_pipeline_layout(device, compatible_push_layout, nullptr);
    VkDevice foreign_device{};
    assert(create_device_api(physical, &device_info, nullptr, &foreign_device) == VK_SUCCESS);
    const auto foreign_create_layout = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        gdpa(foreign_device, "vkCreatePipelineLayout"));
    const auto foreign_destroy_layout = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        gdpa(foreign_device, "vkDestroyPipelineLayout"));
    VkPipelineLayout foreign_layout{};
    assert(foreign_create_layout && foreign_destroy_layout &&
        foreign_create_layout(foreign_device, &compatible_push_info, nullptr,
            &foreign_layout) == VK_SUCCESS);
    expect_rejected_push(foreign_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4);
    foreign_destroy_layout(foreign_device, foreign_layout, nullptr);
    destroy_device_api(foreign_device, nullptr);
    free_commands(device, push_pool, 1, &push_command);
    destroy_command_pool(device, push_pool, nullptr);
    std::puts("PASS vkCmdPushConstants/2: stage/range validation, owned data, compatible layouts, execution state, rollback, aliases and dispatch gate");

    device_allocator_state compatible_allocator_state{};
    VkAllocationCallbacks compatible_allocator{};
    compatible_allocator.pUserData = &compatible_allocator_state;
    compatible_allocator.pfnAllocation = compatible_device_allocate;
    compatible_allocator.pfnReallocation = compatible_device_reallocate;
    compatible_allocator.pfnFree = compatible_device_free;
    destroy_set_layout(device, set_layout, nullptr);
    assert(set_allocator_state.freed == 1);
    destroy_set_layout(device, set_layout, &compatible_allocator);
    assert(set_allocator_state.freed == 1 && compatible_allocator_state.freed == 2);
    // Pipeline layout owns copied binding/range state and no longer depends on
    // the descriptor set layout handle after creation.
    assert(osvgpu_vulkan_fixture_pipeline_layout_state(device, pipeline_layout, 1,
        &copied_binding, 2, ranges));
    destroy_pipeline_layout(device, pipeline_layout, nullptr);
    assert(pipeline_allocator_state.freed == 3);
    destroy_pipeline_layout(device, pipeline_layout, &compatible_allocator);
    assert(pipeline_allocator_state.freed == 3 && compatible_allocator_state.freed == 6);
    destroy_set_layout(device, VK_NULL_HANDLE, nullptr);
    destroy_pipeline_layout(device, VK_NULL_HANDLE, nullptr);
    VkDescriptorSetLayout retained_layout{};
    assert(create_set_layout(device, &set_info, &set_allocator, &retained_layout) ==
        VK_SUCCESS && set_allocator_state.allocated == 7);
    pipeline_info.pSetLayouts = &retained_layout;
    VkPipelineLayout retained_pipeline{};
    assert(create_pipeline_layout(device, &pipeline_info, &pipeline_allocator,
        &retained_pipeline) == VK_SUCCESS && pipeline_allocator_state.allocated == 12);
    destroy_device_api(device, nullptr);
    assert(set_allocator_state.freed == 3 && pipeline_allocator_state.freed == 7);

    // Null per-object allocators inherit the device allocator. A non-null
    // destroy allocator is invalid when creation used null, even though the
    // object storage itself came from the inherited allocator.
    device_allocator_state inherited_device_state{};
    VkAllocationCallbacks inherited_device_allocator{};
    inherited_device_allocator.pUserData = &inherited_device_state;
    inherited_device_allocator.pfnAllocation = device_allocate;
    inherited_device_allocator.pfnReallocation = device_reallocate;
    inherited_device_allocator.pfnFree = device_free;
    VkDevice inherited_device{};
    assert(create_device_api(physical, &device_info, &inherited_device_allocator,
        &inherited_device) == VK_SUCCESS && inherited_device);
    auto inherited_create_set = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
        gdpa(inherited_device, "vkCreateDescriptorSetLayout"));
    auto inherited_destroy_set = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
        gdpa(inherited_device, "vkDestroyDescriptorSetLayout"));
    auto inherited_create_pipeline = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        gdpa(inherited_device, "vkCreatePipelineLayout"));
    auto inherited_destroy_pipeline = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        gdpa(inherited_device, "vkDestroyPipelineLayout"));
    const UINT inherited_device_allocs = inherited_device_state.allocated;
    const UINT inherited_device_frees = inherited_device_state.freed;
    VkDescriptorSetLayout inherited_set{};
    assert(inherited_create_set(inherited_device, &set_info, nullptr, &inherited_set) ==
        VK_SUCCESS && inherited_set &&
        inherited_device_state.allocated == inherited_device_allocs + 2);
    inherited_destroy_set(inherited_device, inherited_set, &compatible_allocator);
    VkPipelineLayoutCreateInfo inherited_pipeline_info{};
    inherited_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    inherited_pipeline_info.setLayoutCount = 1;
    inherited_pipeline_info.pSetLayouts = &inherited_set;
    VkPipelineLayout inherited_pipeline{};
    assert(inherited_create_pipeline(inherited_device, &inherited_pipeline_info, nullptr,
        &inherited_pipeline) == VK_SUCCESS && inherited_pipeline &&
        inherited_device_state.allocated == inherited_device_allocs + 5);
    inherited_destroy_pipeline(inherited_device, inherited_pipeline,
        &compatible_allocator);
    assert(osvgpu_vulkan_fixture_pipeline_layout_state(inherited_device,
        inherited_pipeline, 1, &binding, 0, nullptr) &&
        inherited_device_state.freed == inherited_device_frees);
    inherited_destroy_set(inherited_device, inherited_set, nullptr);
    inherited_destroy_pipeline(inherited_device, inherited_pipeline, nullptr);
    assert(inherited_device_state.freed == inherited_device_frees + 5);
    destroy_device_api(inherited_device, &inherited_device_allocator);
    assert(inherited_device_state.freed == inherited_device_frees + 6);

    // With no device allocator, null object allocators inherit the instance
    // allocator and retain the same explicit-vs-null destruction contract.
    device_allocator_state inherited_instance_state{};
    VkAllocationCallbacks inherited_instance_allocator{};
    inherited_instance_allocator.pUserData = &inherited_instance_state;
    inherited_instance_allocator.pfnAllocation = device_allocate;
    inherited_instance_allocator.pfnReallocation = device_reallocate;
    inherited_instance_allocator.pfnFree = device_free;
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    auto enumerate_adapter = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
            gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    assert(create_instance && enumerate_adapter && set_backend);
    VkInstanceCreateInfo inherited_instance_info{};
    inherited_instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance inherited_instance{};
    assert(create_instance(&inherited_instance_info, &inherited_instance_allocator,
        &inherited_instance) == VK_SUCCESS && inherited_instance &&
        inherited_instance_state.allocated == 1);
    set_backend(inherited_instance, &fixture_discovery_backend);
    uint32_t inherited_physical_count = 1;
    VkPhysicalDevice inherited_physical{};
    assert(enumerate_adapter(inherited_instance, luid, &inherited_physical_count,
        &inherited_physical) == VK_SUCCESS && inherited_physical_count == 1 &&
        inherited_physical);
    const UINT discovery_allocations = inherited_instance_state.allocated;
    const UINT discovery_frees = inherited_instance_state.freed;
    assert(discovery_allocations == 3 && discovery_frees == 0);
    VkDevice instance_inherited_device{};
    assert(create_device_api(inherited_physical, &device_info, nullptr,
        &instance_inherited_device) == VK_SUCCESS && instance_inherited_device);
    inherited_create_set = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
        gdpa(instance_inherited_device, "vkCreateDescriptorSetLayout"));
    inherited_destroy_set = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
        gdpa(instance_inherited_device, "vkDestroyDescriptorSetLayout"));
    inherited_create_pipeline = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        gdpa(instance_inherited_device, "vkCreatePipelineLayout"));
    inherited_destroy_pipeline = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        gdpa(instance_inherited_device, "vkDestroyPipelineLayout"));
    const UINT inherited_instance_allocs = inherited_instance_state.allocated;
    const UINT inherited_instance_frees = inherited_instance_state.freed;
    VkDescriptorSetLayout instance_inherited_set{};
    assert(inherited_create_set(instance_inherited_device, &set_info, nullptr,
        &instance_inherited_set) == VK_SUCCESS && instance_inherited_set &&
        inherited_instance_state.allocated == inherited_instance_allocs + 2);
    inherited_destroy_set(instance_inherited_device, instance_inherited_set,
        &compatible_allocator);
    inherited_pipeline_info.pSetLayouts = &instance_inherited_set;
    VkPipelineLayout instance_inherited_pipeline{};
    assert(inherited_create_pipeline(instance_inherited_device, &inherited_pipeline_info,
        nullptr, &instance_inherited_pipeline) == VK_SUCCESS && instance_inherited_pipeline &&
        inherited_instance_state.allocated == inherited_instance_allocs + 5);
    inherited_destroy_pipeline(instance_inherited_device, instance_inherited_pipeline,
        &compatible_allocator);
    assert(osvgpu_vulkan_fixture_pipeline_layout_state(instance_inherited_device,
        instance_inherited_pipeline, 1, &binding, 0, nullptr) &&
        inherited_instance_state.freed == inherited_instance_frees);
    inherited_destroy_set(instance_inherited_device, instance_inherited_set, nullptr);
    inherited_destroy_pipeline(instance_inherited_device, instance_inherited_pipeline,
        nullptr);
    assert(inherited_instance_state.freed == inherited_instance_frees + 5);
    destroy_device_api(instance_inherited_device, nullptr);
    const UINT discovery_frees_before_destroy = inherited_instance_state.freed;
    assert(discovery_frees_before_destroy == inherited_instance_frees + 5);
    auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(inherited_instance, "vkDestroyInstance"));
    assert(destroy_instance);
    destroy_instance(inherited_instance, &inherited_instance_allocator);
    assert(inherited_instance_state.allocated == discovery_allocations + 5 &&
        inherited_instance_state.freed == discovery_frees_before_destroy +
            (discovery_allocations - discovery_frees) &&
        inherited_instance_state.freed == inherited_instance_state.allocated);

    std::puts("PASS Vulkan descriptor/pipeline layouts: dispatch, copied bindings and push ranges, early input-layout destruction, concurrent distinct-object registry mutation/snapshot, limits, validation, allocator rollback/compatibility and ownership");
}


static void test_public_descriptor_pool_lifecycle(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *),
    VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    const char *maintenance1[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME};
    VkDeviceCreateInfo maintenance_info = device_info;
    maintenance_info.enabledExtensionCount = 2;
    maintenance_info.ppEnabledExtensionNames = maintenance1;
    VkDevice device{};
    assert(create_device_api(physical, &maintenance_info, nullptr, &device) ==
        VK_SUCCESS && device);
    const auto create_set_layout = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
        gdpa(device, "vkCreateDescriptorSetLayout"));
    const auto destroy_set_layout = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
        gdpa(device, "vkDestroyDescriptorSetLayout"));
    const auto create_pool = reinterpret_cast<PFN_vkCreateDescriptorPool>(
        gdpa(device, "vkCreateDescriptorPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyDescriptorPool>(
        gdpa(device, "vkDestroyDescriptorPool"));
    const auto reset_pool = reinterpret_cast<PFN_vkResetDescriptorPool>(
        gdpa(device, "vkResetDescriptorPool"));
    const auto allocate_sets = reinterpret_cast<PFN_vkAllocateDescriptorSets>(
        gdpa(device, "vkAllocateDescriptorSets"));
    const auto free_sets = reinterpret_cast<PFN_vkFreeDescriptorSets>(
        gdpa(device, "vkFreeDescriptorSets"));
    const auto update_sets = reinterpret_cast<PFN_vkUpdateDescriptorSets>(
        gdpa(device, "vkUpdateDescriptorSets"));
    const auto create_pipeline_layout = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        gdpa(device, "vkCreatePipelineLayout"));
    const auto destroy_pipeline_layout = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        gdpa(device, "vkDestroyPipelineLayout"));
    assert(create_set_layout && destroy_set_layout && create_pool && destroy_pool &&
        reset_pool && allocate_sets && free_sets && update_sets &&
        create_pipeline_layout && destroy_pipeline_layout);
    const char *commands[] = {"vkCreateDescriptorPool", "vkDestroyDescriptorPool",
        "vkResetDescriptorPool", "vkAllocateDescriptorSets", "vkFreeDescriptorSets",
        "vkUpdateDescriptorSets"};
    for (const char *name : commands) assert(gipa(instance, name) == gdpa(device, name));

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 2;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layout_info.bindingCount = 2;
    layout_info.pBindings = bindings;
    VkDescriptorSetLayout layout{};
    assert(create_set_layout(device, &layout_info, nullptr, &layout) ==
        VK_SUCCESS && layout);

    const auto apply_template = reinterpret_cast<PFN_vkUpdateDescriptorSetWithTemplateKHR>(
        gdpa(device, "vkUpdateDescriptorSetWithTemplateKHR"));
    const auto create_template = reinterpret_cast<PFN_vkCreateDescriptorUpdateTemplateKHR>(
        gdpa(device, "vkCreateDescriptorUpdateTemplateKHR"));
    const auto destroy_template = reinterpret_cast<PFN_vkDestroyDescriptorUpdateTemplateKHR>(
        gdpa(device, "vkDestroyDescriptorUpdateTemplateKHR"));
    assert(apply_template && create_template && destroy_template &&
        !gdpa(device, "vkUpdateDescriptorSetWithTemplate") &&
        gipa(instance, "vkUpdateDescriptorSetWithTemplateKHR") == nullptr);
    const auto enumerate_device_extensions =
        reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            gipa(instance, "vkEnumerateDeviceExtensionProperties"));
    assert(enumerate_device_extensions);
    uint32_t supported_extension_count = 0;
    assert(enumerate_device_extensions(physical, nullptr, &supported_extension_count,
        nullptr) == VK_SUCCESS);
    VkExtensionProperties supported_extensions[64]{};
    assert(supported_extension_count <= 64);
    assert(enumerate_device_extensions(physical, nullptr, &supported_extension_count,
        supported_extensions) == VK_SUCCESS);
    bool template_extension_advertised = false;
    bool maintenance6_extension_advertised = false;
    for (uint32_t i = 0; i < supported_extension_count; ++i) {
        template_extension_advertised |= std::strcmp(supported_extensions[i].extensionName,
            VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME) == 0;
        maintenance6_extension_advertised |= std::strcmp(supported_extensions[i].extensionName,
            VK_KHR_MAINTENANCE_6_EXTENSION_NAME) == 0;
    }
    assert(template_extension_advertised);
    assert(!maintenance6_extension_advertised);
    device_allocator_state template_state{};
    template_state.lock_probe_device = device;
    VkAllocationCallbacks template_allocator{};
    template_allocator.pUserData = &template_state;
    template_allocator.pfnAllocation = device_allocate;
    template_allocator.pfnReallocation = device_reallocate;
    template_allocator.pfnFree = device_free;
    VkDescriptorUpdateTemplateEntry template_entry{};
    template_entry.dstBinding = 0;
    template_entry.dstArrayElement = 1;
    template_entry.descriptorCount = 1;
    template_entry.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    template_entry.offset = 8;
    template_entry.stride = sizeof(VkDescriptorBufferInfo);
    VkDescriptorUpdateTemplateCreateInfo template_info{};
    template_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO;
    template_info.descriptorUpdateEntryCount = 1;
    template_info.pDescriptorUpdateEntries = &template_entry;
    template_info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    template_info.descriptorSetLayout = layout;
    template_info.pipelineBindPoint = static_cast<VkPipelineBindPoint>(~0u);
    template_info.pipelineLayout = reinterpret_cast<VkPipelineLayout>(
        static_cast<uintptr_t>(1));
    template_info.set = ~uint32_t(0);
    VkDescriptorUpdateTemplate template_handle{};
    device_allocation_fail_countdown = 0;
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device,
        &template_info, &template_allocator, &template_handle) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !template_handle);
    device_allocation_fail_countdown = 1;
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device,
        &template_info, &template_allocator, &template_handle) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !template_handle);
    device_allocation_fail_countdown = -1;
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device,
        &template_info, &template_allocator, &template_handle) == VK_SUCCESS &&
        template_handle && template_state.allocated == 5 && template_state.freed == 1);
    template_entry.dstBinding = 1;
    const VkDescriptorUpdateTemplateEntry expected_template_entry{0, 1, 1,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8, sizeof(VkDescriptorBufferInfo)};
    assert(osvgpu_vulkan_fixture_descriptor_update_template_state(device,
        template_handle, &expected_template_entry, 1));
    VkDescriptorUpdateTemplateEntry bad_entry = template_entry;
    bad_entry.dstBinding = 1;
    bad_entry.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    template_info.pDescriptorUpdateEntries = &bad_entry;
    VkDescriptorUpdateTemplate rejected = reinterpret_cast<VkDescriptorUpdateTemplate>(
        static_cast<uintptr_t>(1));
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device,
        &template_info, nullptr, &rejected) == VK_ERROR_VALIDATION_FAILED && !rejected);
    osvgpu_vulkan_fixture_destroy_descriptor_update_template(device, template_handle,
        nullptr);
    assert(template_state.freed == 1);
    osvgpu_vulkan_fixture_destroy_descriptor_update_template(device, template_handle,
        &template_allocator);
    assert(template_state.freed == 3 && template_state.callbacks_under_device_lock == 0);
    std::puts("PASS descriptor update-template object lifecycle: copied entries, layout/type/range validation, allocator ownership, extension-gated dispatch");

    VkDescriptorPoolSize duplicate_sizes[4]{};
    duplicate_sizes[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2};
    duplicate_sizes[1] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2};
    duplicate_sizes[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    duplicate_sizes[3] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1};
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool_info.maxSets = 3;
    pool_info.poolSizeCount = 4;
    pool_info.pPoolSizes = duplicate_sizes;
    VkDescriptorPool pool{};
    assert(create_pool(device, &pool_info, nullptr, &pool) == VK_SUCCESS && pool);

    VkDescriptorSetAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate_info.descriptorPool = pool;
    allocate_info.descriptorSetCount = 1;
    allocate_info.pSetLayouts = &layout;
    VkDescriptorSet first{};
    assert(allocate_sets(device, &allocate_info, &first) == VK_SUCCESS && first);
    template_entry.dstBinding = 0;
    template_entry.dstArrayElement = 1;
    template_entry.descriptorCount = 1;
    template_entry.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    template_entry.offset = 8;
    template_entry.stride = sizeof(VkDescriptorBufferInfo);
    template_info.pDescriptorUpdateEntries = &template_entry;
    VkDescriptorUpdateTemplate public_template{};
    assert(create_template(device, &template_info, nullptr, &public_template) == VK_SUCCESS &&
        public_template);
    uint8_t template_bytes[8 + sizeof(VkDescriptorBufferInfo)]{};
    const VkDescriptorBufferInfo template_buffer{
        reinterpret_cast<VkBuffer>(0x9abc), 40, 128};
    std::memcpy(template_bytes + 8, &template_buffer, sizeof(template_buffer));
    apply_template(device, first, public_template, template_bytes);
    VkDescriptorBufferInfo stored_template_buffer{};
    VkDescriptorType stored_template_type{};
    size_t stored_template_size = sizeof(stored_template_buffer);
    assert(osvgpu_vulkan_fixture_copy_descriptor_payload(device, first, 0, 1,
        &stored_template_type, &stored_template_buffer, &stored_template_size) &&
        stored_template_type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
        !std::memcmp(&stored_template_buffer, &template_buffer, sizeof(template_buffer)));
    destroy_template(device, public_template, nullptr);
    VkPipelineLayoutCreateInfo pipeline_info{};
    pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipeline_info.setLayoutCount = 1;
    pipeline_info.pSetLayouts = &layout;
    VkPipelineLayout pipeline_layout{};
    assert(create_pipeline_layout(device, &pipeline_info, nullptr, &pipeline_layout) ==
        VK_SUCCESS && pipeline_layout);
    const auto create_command_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(device, "vkCreateCommandPool"));
    const auto destroy_command_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(
        gdpa(device, "vkDestroyCommandPool"));
    const auto allocate_command_buffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(device, "vkAllocateCommandBuffers"));
    const auto free_command_buffers = reinterpret_cast<PFN_vkFreeCommandBuffers>(
        gdpa(device, "vkFreeCommandBuffers"));
    const auto begin_command_buffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        gdpa(device, "vkBeginCommandBuffer"));
    const auto end_command_buffer = reinterpret_cast<PFN_vkEndCommandBuffer>(
        gdpa(device, "vkEndCommandBuffer"));
    const auto reset_command_pool = reinterpret_cast<PFN_vkResetCommandPool>(
        gdpa(device, "vkResetCommandPool"));
    const auto bind_descriptor_sets = reinterpret_cast<PFN_vkCmdBindDescriptorSets>(
        gdpa(device, "vkCmdBindDescriptorSets"));
    assert(!gdpa(device, "vkCmdBindDescriptorSets2") &&
        !gdpa(device, "vkCmdBindDescriptorSets2KHR") &&
        !gipa(instance, "vkCmdBindDescriptorSets2") &&
        !gipa(instance, "vkCmdBindDescriptorSets2KHR"));
    assert(create_command_pool && destroy_command_pool && allocate_command_buffers &&
        free_command_buffers &&
        begin_command_buffer && end_command_buffer && reset_command_pool &&
        bind_descriptor_sets);
    VkCommandPoolCreateInfo command_pool_info{};
    command_pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool command_pool{};
    assert(create_command_pool(device, &command_pool_info, nullptr, &command_pool) ==
        VK_SUCCESS && command_pool);
    VkCommandBufferAllocateInfo command_allocate_info{};
    command_allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_allocate_info.commandPool = command_pool;
    command_allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_allocate_info.commandBufferCount = 1;
    VkCommandBuffer command_buffer{};
    assert(allocate_command_buffers(device, &command_allocate_info, &command_buffer) ==
        VK_SUCCESS && command_buffer);
    VkCommandBufferBeginInfo command_begin_info{};
    command_begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
        0, 1, &first, 0, nullptr);
    assert(osvgpu_vulkan_fixture_descriptor_binding_state(command_buffer, 1,
        pipeline_layout, VK_PIPELINE_BIND_POINT_COMPUTE, 0, 1, &first, 0, nullptr));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_descriptor_binding_state(command_buffer, 0,
        pipeline_layout, VK_PIPELINE_BIND_POINT_COMPUTE, 0, 1, &first, 0, nullptr));
    const auto second_layout = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
        gdpa(device, "vkCreateDescriptorSetLayout"));
    VkDescriptorSetLayoutCreateInfo incompatible_info = layout_info;
    VkDescriptorSetLayoutBinding incompatible_binding = bindings[0];
    incompatible_binding.descriptorCount = 1;
    incompatible_info.bindingCount = 1;
    incompatible_info.pBindings = &incompatible_binding;
    VkDescriptorSetLayout incompatible_layout{};
    assert(second_layout(device, &incompatible_info, nullptr, &incompatible_layout) ==
        VK_SUCCESS && incompatible_layout);
    VkDescriptorSetAllocateInfo incompatible_allocate = allocate_info;
    incompatible_allocate.pSetLayouts = &incompatible_layout;
    VkDescriptorSet incompatible_set{};
    assert(allocate_sets(device, &incompatible_allocate, &incompatible_set) ==
        VK_SUCCESS && incompatible_set);
    VkCommandBuffer bad_buffer{};
    assert(allocate_command_buffers(device, &command_allocate_info, &bad_buffer) ==
        VK_SUCCESS && bad_buffer);
    assert(begin_command_buffer(bad_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(bad_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
        0, 1, &incompatible_set, 0, nullptr);
    assert(end_command_buffer(bad_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    const VkDescriptorSet foreign_set = reinterpret_cast<VkDescriptorSet>(
        static_cast<uintptr_t>(1));
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
        0, 1, &foreign_set, 0, nullptr);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
        1, 1, &first, 0, nullptr);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    const auto push_descriptor_set = reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(
        gdpa(device, "vkCmdPushDescriptorSetKHR"));
    assert(push_descriptor_set && gipa(instance, "vkCmdPushDescriptorSetKHR") == nullptr);
    assert(!gdpa(device, "vkCmdPushDescriptorSet2KHR") &&
        !gdpa(device, "vkCmdPushDescriptorSet2") &&
        !gipa(instance, "vkCmdPushDescriptorSet2KHR") &&
        !gipa(instance, "vkCmdPushDescriptorSet2"));
    assert(!gdpa(device, "vkCmdPushDescriptorSetWithTemplate2KHR") &&
        !gdpa(device, "vkCmdPushDescriptorSetWithTemplate2") &&
        !gipa(instance, "vkCmdPushDescriptorSetWithTemplate2KHR") &&
        !gipa(instance, "vkCmdPushDescriptorSetWithTemplate2"));
    VkDescriptorSetLayoutBinding push_bindings[2]{};
    push_bindings[0].binding = 0;
    push_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    push_bindings[0].descriptorCount = 2;
    push_bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push_bindings[1].binding = 1;
    push_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    push_bindings[1].descriptorCount = 1;
    push_bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo push_layout_info{};
    push_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    push_layout_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    push_layout_info.bindingCount = 2;
    push_layout_info.pBindings = push_bindings;
    VkDescriptorSetLayout push_layout{};
    assert(create_set_layout(device, &push_layout_info, nullptr, &push_layout) ==
        VK_SUCCESS && push_layout);
    VkDescriptorSetLayoutBinding dynamic_push_binding{};
    dynamic_push_binding.binding = 0;
    dynamic_push_binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    dynamic_push_binding.descriptorCount = 1;
    dynamic_push_binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo dynamic_push_info = push_layout_info;
    dynamic_push_info.bindingCount = 1;
    dynamic_push_info.pBindings = &dynamic_push_binding;
    VkDescriptorSetLayout rejected_push_layout{};
    assert(create_set_layout(device, &dynamic_push_info, nullptr,
        &rejected_push_layout) == VK_ERROR_VALIDATION_FAILED && !rejected_push_layout);
    VkPipelineLayoutCreateInfo push_pipeline_info{};
    push_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    push_pipeline_info.setLayoutCount = 1;
    push_pipeline_info.pSetLayouts = &push_layout;
    VkPipelineLayout push_pipeline{};
    assert(create_pipeline_layout(device, &push_pipeline_info, nullptr,
        &push_pipeline) == VK_SUCCESS && push_pipeline);
    // An ordinary set with identical bindings is incompatible with a push slot.
    VkDescriptorSetLayoutCreateInfo ordinary_layout_info = push_layout_info;
    ordinary_layout_info.flags = 0;
    VkDescriptorSetLayout ordinary_push_match_layout{};
    assert(create_set_layout(device, &ordinary_layout_info, nullptr,
        &ordinary_push_match_layout) == VK_SUCCESS && ordinary_push_match_layout);
    const VkDescriptorPoolSize ordinary_push_match_sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}};
    VkDescriptorPoolCreateInfo ordinary_push_match_pool_info{};
    ordinary_push_match_pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    ordinary_push_match_pool_info.maxSets = 1;
    ordinary_push_match_pool_info.poolSizeCount = std::size(ordinary_push_match_sizes);
    ordinary_push_match_pool_info.pPoolSizes = ordinary_push_match_sizes;
    VkDescriptorPool ordinary_push_match_pool{};
    assert(create_pool(device, &ordinary_push_match_pool_info, nullptr,
        &ordinary_push_match_pool) == VK_SUCCESS && ordinary_push_match_pool);
    VkDescriptorSetAllocateInfo ordinary_push_match_allocate{};
    ordinary_push_match_allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ordinary_push_match_allocate.descriptorPool = ordinary_push_match_pool;
    ordinary_push_match_allocate.descriptorSetCount = 1;
    ordinary_push_match_allocate.pSetLayouts = &ordinary_push_match_layout;
    VkDescriptorSet ordinary_push_match{};
    assert(allocate_sets(device, &ordinary_push_match_allocate,
        &ordinary_push_match) == VK_SUCCESS && ordinary_push_match);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        push_pipeline, 0, 1, &ordinary_push_match, 0, nullptr);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    destroy_pool(device, ordinary_push_match_pool, nullptr);
    destroy_set_layout(device, ordinary_push_match_layout, nullptr);
    std::puts("PASS ordinary descriptor bind rejects matching push layout");
    VkDescriptorBufferInfo caller_buffers[2] = {
        {reinterpret_cast<VkBuffer>(0x1111), 16, 80},
        {reinterpret_cast<VkBuffer>(0x2222), 32, 96}};
    VkDescriptorBufferInfo expected_buffers[2];
    std::memcpy(expected_buffers, caller_buffers, sizeof(caller_buffers));
    VkDescriptorImageInfo caller_image{VK_NULL_HANDLE,
        reinterpret_cast<VkImageView>(0x3333), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo expected_image = caller_image;
    VkWriteDescriptorSet push_writes[2]{};
    push_writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    push_writes[0].dstSet = reinterpret_cast<VkDescriptorSet>(0x4444);
    push_writes[0].dstBinding = 0;
    push_writes[0].descriptorCount = 2;
    push_writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    push_writes[0].pBufferInfo = caller_buffers;
    push_writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    push_writes[1].dstBinding = 1;
    push_writes[1].descriptorCount = 1;
    push_writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    push_writes[1].pImageInfo = &caller_image;
    VkWriteDescriptorSet expected_push_writes[2];
    std::memcpy(expected_push_writes, push_writes, sizeof(push_writes));
    expected_push_writes[0].pBufferInfo = expected_buffers;
    expected_push_writes[1].pImageInfo = &expected_image;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    push_descriptor_set(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        push_pipeline, 0, 2, push_writes);
    caller_buffers[0].offset = 700;
    caller_image.imageView = VK_NULL_HANDLE;
    push_writes[0].dstBinding = 99;
    assert(osvgpu_vulkan_fixture_push_descriptor_state(command_buffer, 1,
        push_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0,
        expected_push_writes, 2));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    push_descriptor_set(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
        push_pipeline, 0, 2, expected_push_writes);
    assert(osvgpu_vulkan_fixture_push_descriptor_state(command_buffer, 1,
        push_pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS, 0,
        expected_push_writes, 2));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    push_descriptor_set(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        pipeline_layout, 0, 2, expected_push_writes);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    expected_push_writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    push_descriptor_set(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        push_pipeline, 0, 1, expected_push_writes);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    expected_push_writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    expected_push_writes[0].dstArrayElement = 2;
    push_descriptor_set(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        push_pipeline, 0, 1, expected_push_writes);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_push_descriptor_state(command_buffer, 0,
        push_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0, nullptr, 0));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    expected_push_writes[0].dstArrayElement = 0;
    VkDescriptorBufferInfo push2_buffers[2] = {
        {reinterpret_cast<VkBuffer>(0x6161), 16, 80},
        {reinterpret_cast<VkBuffer>(0x6262), 32, 96}};
    VkDescriptorImageInfo push2_image{VK_NULL_HANDLE,
        reinterpret_cast<VkImageView>(0x6363), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet push2_writes[2];
    std::memcpy(push2_writes, expected_push_writes, sizeof(push2_writes));
    push2_writes[0].pBufferInfo = push2_buffers;
    push2_writes[1].pImageInfo = &push2_image;
    VkWriteDescriptorSet expected_push2_writes[2];
    std::memcpy(expected_push2_writes, push2_writes, sizeof(push2_writes));
    VkDescriptorBufferInfo expected_push2_buffers[2];
    std::memcpy(expected_push2_buffers, push2_buffers, sizeof(push2_buffers));
    VkDescriptorImageInfo expected_push2_image = push2_image;
    expected_push2_writes[0].pBufferInfo = expected_push2_buffers;
    expected_push2_writes[1].pImageInfo = &expected_push2_image;
    VkPushDescriptorSetInfo push_set2_info{};
    push_set2_info.sType = VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO;
    push_set2_info.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push_set2_info.layout = push_pipeline;
    push_set2_info.set = 0;
    push_set2_info.descriptorWriteCount = 2;
    push_set2_info.pDescriptorWrites = push2_writes;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_set2_khr(command_buffer, &push_set2_info);
    push2_buffers[0].offset = 700;
    push2_image.imageView = VK_NULL_HANDLE;
    push2_writes[0].dstBinding = 99;
    assert(osvgpu_vulkan_fixture_push_descriptor_state(command_buffer, 1,
        push_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0, expected_push2_writes, 2));
    assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 1,
        VK_SHADER_STAGE_COMPUTE_BIT));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    push2_buffers[0].offset = expected_push2_buffers[0].offset;
    push2_image.imageView = expected_push2_image.imageView;
    push2_writes[0].dstBinding = expected_push2_writes[0].dstBinding;
    push_set2_info.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_set2_core(command_buffer, &push_set2_info);
    assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 2,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    const VkShaderStageFlags graphics_masks[] = { VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
        VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT };
    for (auto mask : graphics_masks) {
        for (auto mixed : {false, true}) {
            push_set2_info.stageFlags = mask | (mixed ? VK_SHADER_STAGE_COMPUTE_BIT : 0);
            assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
            osvgpu_vulkan_test_push_descriptor_set2_core(command_buffer, &push_set2_info);
            assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer,
                mixed ? 2 : 1, push_set2_info.stageFlags));
            assert(end_command_buffer(command_buffer) == VK_SUCCESS);
            assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
        }
    }
    push_set2_info.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    for (int failure = 3; failure < 6; ++failure) {
        assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
        osvgpu_vulkan_fixture_fail_push_allocation_after(failure);
        osvgpu_vulkan_test_push_descriptor_set2_core(command_buffer, &push_set2_info);
        osvgpu_vulkan_fixture_fail_push_allocation_after(-1);
        assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 0, 0));
        assert(end_command_buffer(command_buffer) == VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    }
    VkBaseInStructure unsupported_push_set2_chain{};
    unsupported_push_set2_chain.sType = VK_STRUCTURE_TYPE_MAX_ENUM;
    push_set2_info.pNext = &unsupported_push_set2_chain;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_set2_khr(command_buffer, &push_set2_info);
    assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 0, 0));
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    push_set2_info.pNext = nullptr;
    push_set2_info.stageFlags = 0x80000000u;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_set2_khr(command_buffer, &push_set2_info);
    assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 0, 0));
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    push_set2_info.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    std::puts("PASS private push-descriptor-2 recorder adapters: stage-mask semantics, payload snapshot, pNext rejection and rollback; transfer-only fixture queue prevents public command qualification");

    const auto push_template_command = reinterpret_cast<PFN_vkCmdPushDescriptorSetWithTemplateKHR>(
        gdpa(device, "vkCmdPushDescriptorSetWithTemplateKHR"));
    assert(push_template_command &&
        gipa(instance, "vkCmdPushDescriptorSetWithTemplateKHR") == nullptr);
    VkDescriptorUpdateTemplateEntry push_template_entries[2]{};
    push_template_entries[0] = {0, 0, 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8,
        sizeof(VkDescriptorBufferInfo) + 8};
    constexpr size_t push_buffer_stride = sizeof(VkDescriptorBufferInfo) + 8;
    constexpr size_t push_image_offset = 8 + 2 * push_buffer_stride;
    push_template_entries[1] = {1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        push_image_offset, sizeof(VkDescriptorImageInfo)};
    VkDescriptorUpdateTemplateCreateInfo push_template_info{};
    push_template_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO;
    push_template_info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR;
    push_template_info.pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
    device_allocator_state template_reuse_state{};
    VkAllocationCallbacks template_reuse_allocator{};
    template_reuse_allocator.pUserData = &template_reuse_state;
    template_reuse_allocator.pfnAllocation = device_allocate;
    template_reuse_allocator.pfnReallocation = device_reallocate;
    template_reuse_allocator.pfnFree = device_free;
    VkPipelineLayout template_creation_pipeline{};
    assert(create_pipeline_layout(device, &push_pipeline_info, &template_reuse_allocator,
        &template_creation_pipeline) == VK_SUCCESS && template_creation_pipeline);
    template_reuse_state.reuse_target = reinterpret_cast<void *>(template_creation_pipeline);
    template_reuse_state.reuse_size = template_reuse_state.first_allocation_size;
    push_template_info.pipelineLayout = template_creation_pipeline;
    push_template_info.set = 0;
    push_template_info.descriptorUpdateEntryCount = 2;
    push_template_info.pDescriptorUpdateEntries = push_template_entries;
    push_template_info.descriptorSetLayout = reinterpret_cast<VkDescriptorSetLayout>(
        static_cast<uintptr_t>(1)); // ignored for push descriptor templates
    for (uint32_t fail = 0; fail < 5; ++fail) {
        shader_module_allocator_state allocation_state{};
        allocation_state.fail_at = fail;
        VkAllocationCallbacks allocation_callbacks{};
        allocation_callbacks.pUserData = &allocation_state;
        allocation_callbacks.pfnAllocation = shader_module_allocate;
        allocation_callbacks.pfnReallocation = shader_module_reallocate;
        allocation_callbacks.pfnFree = shader_module_free;
        VkDescriptorUpdateTemplate failed_template{};
        assert(create_template(device, &push_template_info, &allocation_callbacks,
            &failed_template) == VK_ERROR_OUT_OF_HOST_MEMORY && !failed_template);
        assert_shader_module_allocations_released(allocation_state);
    }
    VkDescriptorUpdateTemplate push_template{};
    assert(create_template(device, &push_template_info, nullptr, &push_template) ==
        VK_SUCCESS && push_template);
    template_reuse_state.reuse_enabled = true;
    destroy_pipeline_layout(device, template_creation_pipeline, &template_reuse_allocator);
    assert(template_reuse_state.reuse_address == template_reuse_state.reuse_target);
    VkPipelineLayoutCreateInfo incompatible_pipeline_info{};
    incompatible_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout reused_template_layout{};
    assert(create_pipeline_layout(device, &incompatible_pipeline_info, &template_reuse_allocator,
        &reused_template_layout) == VK_SUCCESS &&
        reinterpret_cast<void *>(reused_template_layout) == template_reuse_state.reuse_target);
    template_reuse_state.reuse_enabled = false;
    push_template_info.pipelineLayout = push_pipeline;
    VkPipelineLayout compatible_push_pipeline{};
    assert(create_pipeline_layout(device, &push_pipeline_info, nullptr,
        &compatible_push_pipeline) == VK_SUCCESS && compatible_push_pipeline);
    uint8_t push_template_data[push_image_offset + sizeof(VkDescriptorImageInfo)]{};
    const VkDescriptorBufferInfo push_template_buffers[2] = {
        {reinterpret_cast<VkBuffer>(0x5151), 16, 64},
        {reinterpret_cast<VkBuffer>(0x5252), 32, 96}};
    const VkDescriptorImageInfo push_template_image{VK_NULL_HANDLE,
        reinterpret_cast<VkImageView>(0x5353), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    std::memcpy(push_template_data + 8, &push_template_buffers[0],
        sizeof(push_template_buffers[0]));
    std::memcpy(push_template_data + 8 + push_buffer_stride, &push_template_buffers[1],
        sizeof(push_template_buffers[1]));
    std::memcpy(push_template_data + push_image_offset, &push_template_image,
        sizeof(push_template_image));
    VkWriteDescriptorSet expected_template_writes[3]{};
    expected_template_writes[0].dstBinding = 0;
    expected_template_writes[0].descriptorCount = 1;
    expected_template_writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    expected_template_writes[0].pBufferInfo = &push_template_buffers[0];
    expected_template_writes[1] = expected_template_writes[0];
    expected_template_writes[1].dstArrayElement = 1;
    expected_template_writes[1].pBufferInfo = &push_template_buffers[1];
    expected_template_writes[2].dstBinding = 1;
    expected_template_writes[2].descriptorCount = 1;
    expected_template_writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    expected_template_writes[2].pImageInfo = &push_template_image;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    push_template_command(command_buffer, push_template, compatible_push_pipeline, 0,
        push_template_data);
    std::memset(push_template_data, 0, sizeof(push_template_data));
    assert(osvgpu_vulkan_fixture_push_descriptor_state(command_buffer, 1,
        compatible_push_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0,
        expected_template_writes, 3));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    std::memcpy(push_template_data + 8, &push_template_buffers[0],
        sizeof(push_template_buffers[0]));
    std::memcpy(push_template_data + 8 + push_buffer_stride, &push_template_buffers[1],
        sizeof(push_template_buffers[1]));
    std::memcpy(push_template_data + push_image_offset, &push_template_image,
        sizeof(push_template_image));
    VkPushDescriptorSetWithTemplateInfo push_template2_info{};
    push_template2_info.sType =
        VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_WITH_TEMPLATE_INFO;
    push_template2_info.descriptorUpdateTemplate = push_template;
    push_template2_info.layout = compatible_push_pipeline;
    push_template2_info.set = 0;
    push_template2_info.pData = push_template_data;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_template2_khr(command_buffer, &push_template2_info);
    std::memset(push_template_data, 0, sizeof(push_template_data));
    assert(osvgpu_vulkan_fixture_push_descriptor_state(command_buffer, 1,
        compatible_push_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0,
        expected_template_writes, 3));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    std::memcpy(push_template_data + 8, &push_template_buffers[0],
        sizeof(push_template_buffers[0]));
    std::memcpy(push_template_data + 8 + push_buffer_stride, &push_template_buffers[1],
        sizeof(push_template_buffers[1]));
    std::memcpy(push_template_data + push_image_offset, &push_template_image,
        sizeof(push_template_image));
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_template2_core(command_buffer, &push_template2_info);
    std::memset(push_template_data, 0, sizeof(push_template_data));
    assert(osvgpu_vulkan_fixture_push_descriptor_state(command_buffer, 1,
        compatible_push_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0,
        expected_template_writes, 3));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    destroy_template(device, push_template, nullptr);
    destroy_pipeline_layout(device, reused_template_layout, &template_reuse_allocator);

    VkDescriptorUpdateTemplateEntry invalid_offset_entry = push_template_entries[0];
    invalid_offset_entry.descriptorCount = 1;
    invalid_offset_entry.offset = SIZE_MAX;
    push_template_info.descriptorUpdateEntryCount = 1;
    push_template_info.pDescriptorUpdateEntries = &invalid_offset_entry;
    VkDescriptorUpdateTemplate invalid_offset_template{};
    assert(create_template(device, &push_template_info, nullptr,
        &invalid_offset_template) == VK_SUCCESS && invalid_offset_template);
    push_template2_info.descriptorUpdateTemplate = invalid_offset_template;
    push_template2_info.layout = push_pipeline;
    push_template2_info.pData = push_template_data;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_template2_khr(command_buffer, &push_template2_info);
    assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 0, 0));
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    destroy_template(device, invalid_offset_template, nullptr);
    push_template2_info.descriptorUpdateTemplate = reinterpret_cast<VkDescriptorUpdateTemplate>(
        static_cast<uintptr_t>(1));
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_template2_core(command_buffer, &push_template2_info);
    assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 0, 0));
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    push_template2_info.descriptorUpdateTemplate = push_template;
    push_template2_info.pNext = &unsupported_push_set2_chain;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_push_descriptor_template2_khr(command_buffer, &push_template2_info);
    assert(osvgpu_vulkan_fixture_push_descriptor_stage_state(command_buffer, 0, 0));
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    push_template2_info.pNext = nullptr;
    push_template_info.set = 1;
    assert(create_template(device, &push_template_info, nullptr,
        &invalid_offset_template) == VK_ERROR_VALIDATION_FAILED && !invalid_offset_template);
    std::puts("PASS private push-template-2 recorder adapters: retained-template compatibility, shared strided decode and owned payload snapshots, invalid template/offset/pNext rejection and rollback; transfer-only fixture queue prevents public command qualification");

    VkDescriptorSetLayoutBinding dynamic_binding{};
    dynamic_binding.binding = 0;
    dynamic_binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    dynamic_binding.descriptorCount = 1;
    dynamic_binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo dynamic_layout_info{};
    dynamic_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dynamic_layout_info.bindingCount = 1;
    dynamic_layout_info.pBindings = &dynamic_binding;
    VkDescriptorSetLayout dynamic_layout{};
    assert(create_set_layout(device, &dynamic_layout_info, nullptr, &dynamic_layout) ==
        VK_SUCCESS && dynamic_layout);
    VkPipelineLayoutCreateInfo dynamic_pipeline_info{};
    dynamic_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    dynamic_pipeline_info.setLayoutCount = 1;
    dynamic_pipeline_info.pSetLayouts = &dynamic_layout;
    VkPipelineLayout dynamic_pipeline{};
    assert(create_pipeline_layout(device, &dynamic_pipeline_info, nullptr,
        &dynamic_pipeline) == VK_SUCCESS && dynamic_pipeline);
    VkDescriptorSetAllocateInfo dynamic_allocate = allocate_info;
    dynamic_allocate.pSetLayouts = &dynamic_layout;
    VkDescriptorSet dynamic_set{};
    assert(allocate_sets(device, &dynamic_allocate, &dynamic_set) == VK_SUCCESS &&
        dynamic_set);
    const uint32_t dynamic_offset = 4;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        dynamic_pipeline, 0, 1, &dynamic_set, 1, &dynamic_offset);
    assert(osvgpu_vulkan_fixture_descriptor_binding_state(command_buffer, 1,
        dynamic_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0, 1, &dynamic_set,
        1, &dynamic_offset));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    // Both private aliases independently verify the 2-style path. A vertex
    // subset maps to the full graphics bind point; mixed flags add compute.
    uint32_t bind2_offsets[] = {0, 256};
    VkDescriptorSet bind2_sets[] = {dynamic_set};
    const VkDescriptorSet expected_bind2_sets[] = {dynamic_set};
    VkBindDescriptorSetsInfo bind2{};
    bind2.sType = VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO;
    bind2.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    bind2.layout = dynamic_pipeline;
    bind2.firstSet = 0;
    bind2.descriptorSetCount = 1;
    bind2.pDescriptorSets = bind2_sets;
    bind2.dynamicOffsetCount = 1;
    bind2.pDynamicOffsets = bind2_offsets;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_bind_descriptor_sets2_khr(command_buffer, &bind2);
    const uint32_t expected_graphics_offset = 0;
    assert(osvgpu_vulkan_fixture_descriptor_binding_state(command_buffer, 1,
        dynamic_pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 1, expected_bind2_sets,
        1, &expected_graphics_offset));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    // Invalid structure metadata and unsupported stages are rejected before
    // any command record is committed.
    VkBindDescriptorSetsInfo invalid_bind2 = bind2;
    invalid_bind2.stageFlags = 0;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_bind_descriptor_sets2_core(command_buffer, &invalid_bind2);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    invalid_bind2 = bind2;
    invalid_bind2.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_bind_descriptor_sets2_khr(command_buffer, &invalid_bind2);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    bind2.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    const uint32_t mixed_offset = 4;
    bind2.dynamicOffsetCount = 1;
    bind2.pDynamicOffsets = &mixed_offset;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_bind_descriptor_sets2_core(command_buffer, &bind2);
    assert(osvgpu_vulkan_fixture_descriptor_binding_state(command_buffer, 2,
        dynamic_pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 1,
        expected_bind2_sets, 1, &mixed_offset, VK_PIPELINE_BIND_POINT_COMPUTE));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    bind2.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bind2.pDescriptorSets = &dynamic_set;
    bind2.dynamicOffsetCount = 1;
    bind2.pDynamicOffsets = &dynamic_offset;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_bind_descriptor_sets2_khr(command_buffer, &bind2);
    const VkDescriptorSet stale_bind2_set = dynamic_set;
    assert(free_sets(device, pool, 1, &stale_bind2_set) == VK_SUCCESS);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    dynamic_set = VK_NULL_HANDLE;
    assert(allocate_sets(device, &dynamic_allocate, &dynamic_set) == VK_SUCCESS && dynamic_set);

    // Handle and offset arrays are snapshotted at record time.
    bind2.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    bind2.layout = dynamic_pipeline;
    bind2.dynamicOffsetCount = 1;
    bind2.pDynamicOffsets = bind2_offsets;
    bind2.pDescriptorSets = bind2_sets;
    bind2_sets[0] = dynamic_set;
    bind2_offsets[0] = 4;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_bind_descriptor_sets2_khr(command_buffer, &bind2);
    bind2_sets[0] = first;
    bind2_offsets[0] = 128;
    const uint32_t copied_offset = 4;
    assert(osvgpu_vulkan_fixture_descriptor_binding_state(command_buffer, 1,
        dynamic_pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 1, &dynamic_set,
        1, &copied_offset));
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    const VkDescriptorSet bind2_foreign_set = reinterpret_cast<VkDescriptorSet>(
        static_cast<uintptr_t>(1));
    bind2.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    bind2.layout = pipeline_layout;
    bind2.dynamicOffsetCount = 0;
    bind2.pDynamicOffsets = nullptr;
    bind2.pDescriptorSets = &bind2_foreign_set;
    assert(begin_command_buffer(bad_buffer, &command_begin_info) == VK_SUCCESS);
    osvgpu_vulkan_test_bind_descriptor_sets2_core(bad_buffer, &bind2);
    assert(end_command_buffer(bad_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    bind2.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    bind2.layout = dynamic_pipeline;
    bind2.pDescriptorSets = &dynamic_set;
    bind2.dynamicOffsetCount = 1;
    bind2.pDynamicOffsets = &dynamic_offset;
    const int bind2_allocation_failures[] = {1, 3, 4, 5};
    for (int failure_after : bind2_allocation_failures) {
        assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
        const uint32_t previous_offset = 0;
        bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            dynamic_pipeline, 0, 1, &dynamic_set, 1, &previous_offset);
        bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            dynamic_pipeline, 0, 1, &dynamic_set, 1, &previous_offset);
        osvgpu_vulkan_fixture_fail_command_record_allocation_after(failure_after);
        osvgpu_vulkan_test_bind_descriptor_sets2_khr(command_buffer, &bind2);
        osvgpu_vulkan_fixture_fail_command_record_allocation_after(-1);
        assert(osvgpu_vulkan_fixture_descriptor_binding_state(command_buffer, 2,
            dynamic_pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 1,
            &dynamic_set, 1, &previous_offset, VK_PIPELINE_BIND_POINT_COMPUTE));
        assert(end_command_buffer(command_buffer) == VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    }
    std::puts("PASS private vkCmdBindDescriptorSets2 core/KHR fixture: whole-bind-point stage mapping, mixed graphics/compute records, owned handle/offset snapshots, stale-set rejection, allocation rollback at 1/3/4/5 and public capability gates; no shader consumption claim");
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        dynamic_pipeline, 0, 1, &dynamic_set, 0, nullptr);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    const uint32_t misaligned_dynamic_offset = 3;
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        dynamic_pipeline, 0, 1, &dynamic_set, 1, &misaligned_dynamic_offset);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        dynamic_pipeline, 0, 1, &dynamic_set, 1, &dynamic_offset);
    assert(free_sets(device, pool, 1, &dynamic_set) == VK_SUCCESS);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    const auto get_binding_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(
        gdpa(device, "vkGetDeviceQueue"));
    const auto submit_binding_commands = reinterpret_cast<PFN_vkQueueSubmit>(
        gdpa(device, "vkQueueSubmit"));
    assert(get_binding_queue && submit_binding_commands);
    VkQueue binding_queue{};
    get_binding_queue(device, 0, 0, &binding_queue);
    assert(binding_queue && allocate_sets(device, &dynamic_allocate, &dynamic_set) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    bind_descriptor_sets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        dynamic_pipeline, 0, 1, &dynamic_set, 1, &dynamic_offset);
    assert(end_command_buffer(command_buffer) == VK_SUCCESS);
    assert(free_sets(device, pool, 1, &dynamic_set) == VK_SUCCESS);
    VkSubmitInfo stale_binding{};
    stale_binding.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    stale_binding.commandBufferCount = 1;
    stale_binding.pCommandBuffers = &command_buffer;
    assert(submit_binding_commands(binding_queue, 1, &stale_binding, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);

    // Defensive invalid-usage regression: freeing a set after recording a
    // secondary bind must make the secondary and its executing primary fail.
    VkCommandBufferAllocateInfo secondary_allocate = command_allocate_info;
    secondary_allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    VkCommandBuffer secondary_buffer{};
    assert(allocate_command_buffers(device, &secondary_allocate, &secondary_buffer) ==
        VK_SUCCESS && secondary_buffer);
    VkCommandBufferBeginInfo secondary_begin_info{};
    secondary_begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VkCommandBufferInheritanceInfo inheritance{};
    inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
    secondary_begin_info.pInheritanceInfo = &inheritance;
    assert(begin_command_buffer(secondary_buffer, &secondary_begin_info) == VK_SUCCESS);
    assert(allocate_sets(device, &dynamic_allocate, &dynamic_set) == VK_SUCCESS);
    bind_descriptor_sets(secondary_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        dynamic_pipeline, 0, 1, &dynamic_set, 1, &dynamic_offset);
    assert(end_command_buffer(secondary_buffer) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    const auto execute_commands = reinterpret_cast<PFN_vkCmdExecuteCommands>(
        gdpa(device, "vkCmdExecuteCommands"));
    assert(execute_commands);
    execute_commands(command_buffer, 1, &secondary_buffer);
    assert(free_sets(device, pool, 1, &dynamic_set) == VK_SUCCESS);
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    const UINT before_stale_secondary_submit = api_expected_copy_index;
    assert(submit_binding_commands(binding_queue, 1, &stale_binding, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == before_stale_secondary_submit);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    free_command_buffers(device, command_pool, 1, &secondary_buffer);

    // Defensive regression: replacing a referenced layout at the same address
    // must not revive a secondary command buffer's dependency.
    device_allocator_state reuse_state{};
    VkAllocationCallbacks reuse_allocator{};
    reuse_allocator.pUserData = &reuse_state;
    reuse_allocator.pfnAllocation = device_allocate;
    reuse_allocator.pfnReallocation = device_reallocate;
    reuse_allocator.pfnFree = device_free;
    VkPipelineLayout reused_pipeline{};
    assert(create_pipeline_layout(device, &dynamic_pipeline_info, &reuse_allocator,
        &reused_pipeline) == VK_SUCCESS && reused_pipeline);
    reuse_state.reuse_target = reinterpret_cast<void *>(reused_pipeline);
    // A layout's allocation is the first allocation for this create. Use its
    // actual callback size instead of mirroring the private layout structure.
    reuse_state.reuse_size = reuse_state.first_allocation_size;
    assert(allocate_command_buffers(device, &secondary_allocate, &secondary_buffer) ==
        VK_SUCCESS && secondary_buffer);
    assert(begin_command_buffer(secondary_buffer, &secondary_begin_info) == VK_SUCCESS);
    assert(allocate_sets(device, &dynamic_allocate, &dynamic_set) == VK_SUCCESS);
    bind_descriptor_sets(secondary_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        reused_pipeline, 0, 1, &dynamic_set, 1, &dynamic_offset);
    assert(end_command_buffer(secondary_buffer) == VK_SUCCESS);
    assert(begin_command_buffer(command_buffer, &command_begin_info) == VK_SUCCESS);
    execute_commands(command_buffer, 1, &secondary_buffer);
    reuse_state.reuse_enabled = true;
    destroy_pipeline_layout(device, reused_pipeline, &reuse_allocator);
    assert(reuse_state.reuse_address == reuse_state.reuse_target);
    assert(create_pipeline_layout(device, &dynamic_pipeline_info, &reuse_allocator,
        &reused_pipeline) == VK_SUCCESS &&
        reinterpret_cast<void *>(reused_pipeline) == reuse_state.reuse_target &&
        !reuse_state.reuse_address);
    reuse_state.reuse_enabled = false;
    assert(end_command_buffer(command_buffer) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_command_pool(device, command_pool, 0) == VK_SUCCESS);
    free_command_buffers(device, command_pool, 1, &secondary_buffer);
    destroy_pipeline_layout(device, reused_pipeline, &reuse_allocator);
    assert(free_sets(device, pool, 1, &dynamic_set) == VK_SUCCESS);

    // Recording into a separate command pool must not be touched by
    // descriptor-set teardown running on another thread.
    VkCommandPool recording_pool{};
    assert(create_command_pool(device, &command_pool_info, nullptr, &recording_pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo recording_allocate = command_allocate_info;
    recording_allocate.commandPool = recording_pool;
    VkCommandBuffer recording_buffer{};
    assert(allocate_command_buffers(device, &recording_allocate, &recording_buffer) == VK_SUCCESS);
    std::thread recording_worker([&] {
        for (unsigned i = 0; i < 128; ++i) {
            assert(begin_command_buffer(recording_buffer, &command_begin_info) == VK_SUCCESS);
            bind_descriptor_sets(recording_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                pipeline_layout, 0, 1, &first, 0, nullptr);
            assert(end_command_buffer(recording_buffer) == VK_SUCCESS);
            assert(reset_command_pool(device, recording_pool, 0) == VK_SUCCESS);
        }
    });
    for (unsigned i = 0; i < 128; ++i) {
        assert(allocate_sets(device, &dynamic_allocate, &dynamic_set) == VK_SUCCESS);
        assert(free_sets(device, pool, 1, &dynamic_set) == VK_SUCCESS);
    }
    recording_worker.join();
    destroy_command_pool(device, recording_pool, nullptr);
    std::puts("PASS descriptor binding lifetime: stale submit rejected and concurrent recording survives unrelated set teardown");
    std::puts("PASS vkCmdBindDescriptorSets fixture: ownership/layout/range checks, dynamic offset count/alignment, handle/offset snapshots, reset and set-free invalidation; no graphics/compute descriptor execution");
    destroy_pipeline_layout(device, dynamic_pipeline, nullptr);
    destroy_set_layout(device, dynamic_layout, nullptr);
    free_command_buffers(device, command_pool, 1, &bad_buffer);
    destroy_set_layout(device, incompatible_layout, nullptr);
    assert(free_sets(device, pool, 1, &incompatible_set) == VK_SUCCESS);
    destroy_command_pool(device, command_pool, nullptr);
    destroy_pipeline_layout(device, pipeline_layout, nullptr);
    VkDescriptorBufferInfo buffer_infos[2] = {
        {reinterpret_cast<VkBuffer>(0x1234), 16, 64},
        {reinterpret_cast<VkBuffer>(0x5678), 32, 96}};
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = first;
    write.dstBinding = 0;
    write.descriptorCount = 2;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo = buffer_infos;
    update_sets(device, 1, &write, 0, nullptr);
    VkDescriptorBufferInfo stored_buffer{};
    VkDescriptorType stored_type{};
    size_t stored_size = sizeof(stored_buffer);
    assert(osvgpu_vulkan_fixture_copy_descriptor_payload(device, first, 0, 1,
        &stored_type, &stored_buffer, &stored_size) &&
        stored_type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
        !std::memcmp(&stored_buffer, &buffer_infos[1], sizeof(stored_buffer)));
    write.dstArrayElement = 1;
    write.descriptorCount = 1;
    VkDescriptorBufferInfo replacement_info = buffer_infos[1];
    replacement_info.offset = 48;
    write.pBufferInfo = &replacement_info;
    update_sets(device, 1, &write, 0, nullptr);
    stored_size = sizeof(stored_buffer);
    assert(osvgpu_vulkan_fixture_copy_descriptor_payload(device, first, 0, 1,
        &stored_type, &stored_buffer, &stored_size) && stored_buffer.offset == 48);
    write.dstArrayElement = 0;
    write.descriptorCount = 2;
    write.pBufferInfo = buffer_infos;
    write.dstBinding = 1;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    update_sets(device, 1, &write, 0, nullptr);
    stored_size = sizeof(stored_buffer);
    assert(osvgpu_vulkan_fixture_copy_descriptor_payload(device, first, 1, 0,
        &stored_type, &stored_buffer, &stored_size) &&
        stored_type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
        stored_buffer.buffer == VK_NULL_HANDLE && stored_buffer.offset == 0 &&
        stored_buffer.range == 0);
    write.dstBinding = 99;
    update_sets(device, 1, &write, 0, nullptr);
    write.dstSet = reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(1));
    update_sets(device, 1, &write, 0, nullptr);
    VkCopyDescriptorSet descriptor_copy{};
    descriptor_copy.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
    descriptor_copy.srcSet = first;
    descriptor_copy.srcBinding = 0;
    descriptor_copy.dstSet = first;
    descriptor_copy.dstBinding = 0;
    descriptor_copy.dstArrayElement = 1;
    descriptor_copy.descriptorCount = 1;
    update_sets(device, 0, nullptr, 1, &descriptor_copy);
    stored_buffer = {};
    stored_size = sizeof(stored_buffer);
    assert(osvgpu_vulkan_fixture_copy_descriptor_payload(device, first, 0, 1,
        &stored_type, &stored_buffer, &stored_size) &&
        !std::memcmp(&stored_buffer, &buffer_infos[0], sizeof(stored_buffer)));
    // Duplicate pool-size entries sum to the exact two-uniform/one-storage quota.
    VkDescriptorSetLayout batch_layouts[2] = {layout, layout};
    allocate_info.descriptorSetCount = 2;
    allocate_info.pSetLayouts = batch_layouts;
    VkDescriptorSet quota_batch[2] = {
        reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(1)),
        reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(2))};
    assert(allocate_sets(device, &allocate_info, quota_batch) ==
        VK_ERROR_OUT_OF_POOL_MEMORY && !quota_batch[0] && !quota_batch[1]);
    const VkDescriptorSet with_nulls[3] = {VK_NULL_HANDLE, first, VK_NULL_HANDLE};
    assert(free_sets(device, pool, 3, with_nulls) == VK_SUCCESS);
    allocate_info.descriptorSetCount = 1;
    allocate_info.pSetLayouts = &layout;
    assert(allocate_sets(device, &allocate_info, &first) == VK_SUCCESS && first);
    // Descriptor sets own copied layout definitions, not a borrowed layout handle.
    destroy_set_layout(device, layout, nullptr);
    const VkDescriptorSet free_after_layout_destroy[2] = {VK_NULL_HANDLE, first};
    assert(free_sets(device, pool, 2, free_after_layout_destroy) == VK_SUCCESS);
    destroy_pool(device, pool, nullptr);

    // Exercise ordered writes and copies over consecutive compatible bindings,
    // including a zero-count binding and an omitted binding number.
    VkDescriptorSetLayoutBinding span_bindings[4]{};
    span_bindings[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    span_bindings[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, 0, nullptr};
    span_bindings[2] = {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    span_bindings[3] = {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo span_info{};
    span_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    span_info.bindingCount = 4; span_info.pBindings = span_bindings;
    VkDescriptorSetLayout span_layout{};
    assert(create_set_layout(device, &span_info, nullptr, &span_layout) == VK_SUCCESS);
    VkDescriptorUpdateTemplateEntry span_entry{0, 0, 3,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0, sizeof(VkDescriptorBufferInfo)};
    VkDescriptorUpdateTemplateCreateInfo span_template_info{};
    span_template_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO;
    span_template_info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    span_template_info.descriptorSetLayout = span_layout;
    span_template_info.descriptorUpdateEntryCount = 1;
    span_template_info.pDescriptorUpdateEntries = &span_entry;
    VkDescriptorUpdateTemplate span_template{};
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device,
        &span_template_info, nullptr, &span_template) == VK_SUCCESS);
    osvgpu_vulkan_fixture_destroy_descriptor_update_template(device, span_template, nullptr);
    span_entry.descriptorCount = 4;
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device,
        &span_template_info, nullptr, &span_template) == VK_ERROR_VALIDATION_FAILED);
    span_bindings[2].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayout incompatible_span_layout{};
    assert(create_set_layout(device, &span_info, nullptr, &incompatible_span_layout) == VK_SUCCESS);
    span_template_info.descriptorSetLayout = incompatible_span_layout;
    span_entry.descriptorCount = 2;
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device,
        &span_template_info, nullptr, &span_template) == VK_ERROR_VALIDATION_FAILED);
    destroy_set_layout(device, incompatible_span_layout, nullptr);
    span_bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    span_template_info.descriptorSetLayout = span_layout;
    span_entry.descriptorCount = 3;
    assert(create_template(device, &span_template_info, nullptr, &span_template) ==
        VK_SUCCESS && span_template);
    VkDescriptorPoolSize span_size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 6};
    VkDescriptorPoolCreateInfo span_pool_info{};
    span_pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    span_pool_info.maxSets = 2; span_pool_info.poolSizeCount = 1;
    span_pool_info.pPoolSizes = &span_size;
    device_allocator_state span_state{};
    VkAllocationCallbacks span_allocator{};
    span_allocator.pUserData = &span_state; span_allocator.pfnAllocation = device_allocate;
    span_allocator.pfnReallocation = device_reallocate; span_allocator.pfnFree = device_free;
    VkDescriptorPool span_pool{};
    assert(create_pool(device, &span_pool_info, &span_allocator, &span_pool) == VK_SUCCESS);
    VkDescriptorSetAllocateInfo span_alloc{};
    span_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    span_alloc.descriptorPool = span_pool; span_alloc.descriptorSetCount = 1;
    span_alloc.pSetLayouts = &span_layout;
    VkDescriptorSet span_set{};
    assert(allocate_sets(device, &span_alloc, &span_set) == VK_SUCCESS);
    VkDescriptorBufferInfo span_data[3] = {{reinterpret_cast<VkBuffer>(1), 1, 10},
        {reinterpret_cast<VkBuffer>(2), 2, 20}, {reinterpret_cast<VkBuffer>(3), 3, 30}};
    VkWriteDescriptorSet span_write{};
    span_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; span_write.dstSet = span_set;
    span_write.dstBinding = 0; span_write.descriptorCount = 3;
    span_write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; span_write.pBufferInfo = span_data;
    span_write.pImageInfo = reinterpret_cast<const VkDescriptorImageInfo *>(1);
    span_write.pTexelBufferView = reinterpret_cast<const VkBufferView *>(1);
    const UINT alloc_before = span_state.allocated, free_before = span_state.freed;
    for (int n = 0; n < 8; ++n) update_sets(device, 1, &span_write, 0, nullptr);
    assert(span_state.allocated - alloc_before == span_state.freed - free_before);
    auto check_span = [&](uint32_t binding, const VkDescriptorBufferInfo &expected) {
        VkDescriptorBufferInfo value{}; VkDescriptorType type{}; size_t size = sizeof(value);
        assert(osvgpu_vulkan_fixture_copy_descriptor_payload(device, span_set, binding, 0,
            &type, &value, &size) && !std::memcmp(&value, &expected, sizeof(value)));
    };
    check_span(0, span_data[0]); check_span(3, span_data[1]); check_span(4, span_data[2]);
    VkDescriptorBufferInfo template_span_data[3] = {
        {reinterpret_cast<VkBuffer>(11), 11, 110},
        {reinterpret_cast<VkBuffer>(12), 12, 120},
        {reinterpret_cast<VkBuffer>(13), 13, 130}};
    const UINT template_alloc_before = span_state.allocated;
    const UINT template_free_before = span_state.freed;
    device_allocation_fail_countdown = 1;
    apply_template(device, span_set, span_template, template_span_data);
    device_allocation_fail_countdown = -1;
    assert(span_state.allocated - template_alloc_before ==
        span_state.freed - template_free_before + 1);
    check_span(0, span_data[0]); check_span(3, span_data[1]); check_span(4, span_data[2]);
    apply_template(device, span_set, span_template, template_span_data);
    check_span(0, template_span_data[0]); check_span(3, template_span_data[1]);
    check_span(4, template_span_data[2]);
    std::memcpy(span_data, template_span_data, sizeof(span_data));
    VkDescriptorSet span_destination{};
    assert(allocate_sets(device, &span_alloc, &span_destination) == VK_SUCCESS);
    VkCopyDescriptorSet span_copy{};
    span_copy.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
    span_copy.srcSet = span_set; span_copy.dstSet = span_destination;
    span_copy.srcBinding = 0; span_copy.dstBinding = 0; span_copy.descriptorCount = 3;
    update_sets(device, 0, nullptr, 1, &span_copy);
    for (uint32_t n = 0; n < 3; ++n) {
        const uint32_t binding = n == 0 ? 0 : n + 2;
        VkDescriptorBufferInfo value{}; VkDescriptorType type{}; size_t size = sizeof(value);
        assert(osvgpu_vulkan_fixture_copy_descriptor_payload(device, span_destination,
            binding, 0, &type, &value, &size) &&
            !std::memcmp(&value, &span_data[n], sizeof(value)));
    }
    VkDescriptorBufferInfo replacement{reinterpret_cast<VkBuffer>(4), 4, 40};
    span_write.descriptorCount = 1; span_write.pBufferInfo = &replacement;
    VkCopyDescriptorSet ordered[2]{};
    for (auto &copy : ordered) { copy.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
        copy.srcSet = span_set; copy.dstSet = span_set; copy.descriptorCount = 1; }
    ordered[0].srcBinding = 0; ordered[0].dstBinding = 3;
    ordered[1].srcBinding = 3; ordered[1].dstBinding = 4;
    update_sets(device, 1, &span_write, 2, ordered);
    check_span(0, replacement); check_span(3, replacement); check_span(4, replacement);
    span_write.descriptorCount = 3; span_write.pBufferInfo = span_data;
    const UINT fail_alloc = span_state.allocated, fail_free = span_state.freed;
    device_allocation_fail_countdown = 1;
    update_sets(device, 1, &span_write, 0, nullptr);
    assert(span_state.allocated - fail_alloc == span_state.freed - fail_free + 1);
    check_span(0, replacement); check_span(3, replacement); check_span(4, replacement);
    destroy_pool(device, span_pool, &span_allocator);
    destroy_set_layout(device, span_layout, nullptr);
    destroy_template(device, span_template, nullptr);
    // The counter includes the rejected callback once for each injected OOM:
    // one template batch and one ordinary update batch.
    assert(span_state.allocated == span_state.freed + 2);
    std::puts("PASS Vulkan descriptor update templates: KHR device gating, strided writes across compatible bindings, transactional allocator rollback and owned template lifecycle");

    // Failing the second set payload after the first is complete rolls the
    // whole batch back, nulls every output, and leaves the pool reusable.
    device_allocator_state explicit_state{};
    explicit_state.lock_probe_device = device;
    VkAllocationCallbacks explicit_allocator{};
    explicit_allocator.pUserData = &explicit_state;
    explicit_allocator.pfnAllocation = device_allocate;
    explicit_allocator.pfnReallocation = device_reallocate;
    explicit_allocator.pfnFree = device_free;
    VkDescriptorSetLayout oom_layout{};
    assert(create_set_layout(device, &layout_info, nullptr, &oom_layout) ==
        VK_SUCCESS && oom_layout);
    VkDescriptorPoolCreateInfo oom_pool_info = pool_info;
    oom_pool_info.maxSets = 2;
    VkDescriptorPoolSize oom_sizes[2] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    oom_pool_info.poolSizeCount = 2;
    oom_pool_info.pPoolSizes = oom_sizes;
    VkDescriptorPool oom_pool{};
    assert(create_pool(device, &oom_pool_info, &explicit_allocator, &oom_pool) ==
        VK_SUCCESS && oom_pool && explicit_state.allocated == 1);
    // A null destroy allocator does not destroy an explicitly allocated pool.
    destroy_pool(device, oom_pool, nullptr);
    assert(reset_pool(device, oom_pool, 0) == VK_SUCCESS && explicit_state.freed == 0);
    VkDescriptorSetLayout oom_layouts[2] = {oom_layout, oom_layout};
    allocate_info.descriptorPool = oom_pool;
    allocate_info.descriptorSetCount = 2;
    allocate_info.pSetLayouts = oom_layouts;
    VkDescriptorSet oom_batch[2] = {
        reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(3)),
        reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(4))};
    device_allocation_fail_countdown = 5;
    assert(allocate_sets(device, &allocate_info, oom_batch) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !oom_batch[0] && !oom_batch[1]);
    device_allocation_fail_countdown = -1;
    assert(explicit_state.allocated == 7 && explicit_state.freed == 5 &&
        explicit_state.callbacks_under_device_lock == 0);
    assert(allocate_sets(device, &allocate_info, oom_batch) == VK_SUCCESS &&
        oom_batch[0] && oom_batch[1]);
    destroy_set_layout(device, oom_layout, nullptr);
    const VkDescriptorSet partial_free[2] = {oom_batch[0], VK_NULL_HANDLE};
    assert(free_sets(device, oom_pool, 2, partial_free) == VK_SUCCESS);
    // Destroying the pool implicitly frees its remaining live descriptor set.
    VkAllocationCallbacks compatible_allocator = explicit_allocator;
    compatible_allocator.pfnAllocation = compatible_device_allocate;
    compatible_allocator.pfnReallocation = compatible_device_reallocate;
    compatible_allocator.pfnFree = compatible_device_free;
    destroy_pool(device, oom_pool, &compatible_allocator);
    assert(explicit_state.allocated == explicit_state.freed + 1 &&
        explicit_state.callbacks_under_device_lock == 0);

    // maxSets exhaustion and reset/reuse are legal here because maintenance1 is
    // explicitly enabled on this Vulkan 1.0 device.
    VkDescriptorSetLayout reset_layout{};
    assert(create_set_layout(device, &layout_info, nullptr, &reset_layout) ==
        VK_SUCCESS && reset_layout);
    VkDescriptorPoolCreateInfo reset_info{};
    reset_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    reset_info.maxSets = 1;
    reset_info.poolSizeCount = 2;
    VkDescriptorPoolSize reset_sizes[2] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    reset_info.pPoolSizes = reset_sizes;
    VkDescriptorPool reset_test_pool{};
    assert(create_pool(device, &reset_info, nullptr, &reset_test_pool) ==
        VK_SUCCESS && reset_test_pool);
    allocate_info.descriptorPool = reset_test_pool;
    allocate_info.descriptorSetCount = 1;
    allocate_info.pSetLayouts = &reset_layout;
    VkDescriptorSet old_set{};
    assert(allocate_sets(device, &allocate_info, &old_set) == VK_SUCCESS && old_set);
    VkDescriptorSet max_sets_overflow{};
    assert(allocate_sets(device, &allocate_info, &max_sets_overflow) ==
        VK_ERROR_OUT_OF_POOL_MEMORY && !max_sets_overflow);
    destroy_set_layout(device, reset_layout, nullptr);
    assert(reset_pool(device, reset_test_pool, 0) == VK_SUCCESS);
    VkDescriptorSetLayout reused_layout{};
    assert(create_set_layout(device, &layout_info, nullptr, &reused_layout) ==
        VK_SUCCESS && reused_layout);
    allocate_info.pSetLayouts = &reused_layout;
    VkDescriptorSet reused_set{};
    assert(allocate_sets(device, &allocate_info, &reused_set) == VK_SUCCESS && reused_set);
    destroy_set_layout(device, reused_layout, nullptr);
    destroy_pool(device, reset_test_pool, nullptr);
    destroy_device_api(device, nullptr);

    // Null pool allocators inherit from the device; set storage is released by
    // reset and pool destruction, then the device allocation is released too.
    device_allocator_state device_state{};
    VkAllocationCallbacks device_allocator{};
    device_allocator.pUserData = &device_state;
    device_allocator.pfnAllocation = device_allocate;
    device_allocator.pfnReallocation = device_reallocate;
    device_allocator.pfnFree = device_free;
    VkDevice device_inherited{};
    assert(create_device_api(physical, &maintenance_info, &device_allocator,
        &device_inherited) == VK_SUCCESS && device_inherited);
    device_state.lock_probe_device = device_inherited;
    VkDescriptorSetLayoutCreateInfo empty_layout_info{};
    empty_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    VkDescriptorSetLayout device_layout{};
    assert(create_set_layout(device_inherited, &empty_layout_info, nullptr,
        &device_layout) == VK_SUCCESS && device_layout);
    VkDescriptorPoolCreateInfo empty_pool_info{};
    empty_pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    empty_pool_info.maxSets = 1;
    VkDescriptorPool device_pool{};
    assert(create_pool(device_inherited, &empty_pool_info, nullptr, &device_pool) ==
        VK_SUCCESS && device_pool);
    allocate_info.descriptorPool = device_pool;
    allocate_info.pSetLayouts = &device_layout;
    VkDescriptorSet device_set{};
    assert(allocate_sets(device_inherited, &allocate_info, &device_set) ==
        VK_SUCCESS && device_set);
    destroy_set_layout(device_inherited, device_layout, nullptr);
    assert(reset_pool(device_inherited, device_pool, 0) == VK_SUCCESS);
    destroy_pool(device_inherited, device_pool, nullptr);
    assert(device_state.callbacks_under_device_lock == 0);
    assert(create_set_layout(device_inherited, &empty_layout_info, nullptr,
        &device_layout) == VK_SUCCESS && device_layout);
    VkDescriptorUpdateTemplateCreateInfo teardown_template_info{};
    teardown_template_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO;
    teardown_template_info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    teardown_template_info.descriptorSetLayout = device_layout;
    VkDescriptorUpdateTemplate teardown_template{};
    assert(osvgpu_vulkan_fixture_create_descriptor_update_template(device_inherited,
        &teardown_template_info, nullptr, &teardown_template) == VK_SUCCESS &&
        teardown_template);
    destroy_device_api(device_inherited, &device_allocator);
    assert(device_state.allocated == device_state.freed &&
        device_state.callbacks_under_device_lock == 0);

    // With no device allocator, pool and set storage inherits from the instance.
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    auto enumerate_adapter = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
            gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    assert(create_instance && enumerate_adapter);
    device_allocator_state instance_state{};
    VkAllocationCallbacks instance_allocator{};
    instance_allocator.pUserData = &instance_state;
    instance_allocator.pfnAllocation = device_allocate;
    instance_allocator.pfnReallocation = device_reallocate;
    instance_allocator.pfnFree = device_free;
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance inherited_instance{};
    assert(create_instance(&instance_info, &instance_allocator, &inherited_instance) ==
        VK_SUCCESS && inherited_instance);
    assert(set_backend);
    set_backend(inherited_instance, &fixture_discovery_backend);
    auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(inherited_instance, "vkDestroyInstance"));
    assert(destroy_instance);
    uint32_t physical_count = 1;
    VkPhysicalDevice inherited_physical{};
    assert(enumerate_adapter(inherited_instance, luid, &physical_count,
        &inherited_physical) == VK_SUCCESS && physical_count == 1 && inherited_physical);
    VkDevice instance_inherited{};
    assert(create_device_api(inherited_physical, &maintenance_info, nullptr,
        &instance_inherited) == VK_SUCCESS && instance_inherited);
    instance_state.lock_probe_device = instance_inherited;
    const auto inherited_create_pool = reinterpret_cast<PFN_vkCreateDescriptorPool>(
        gdpa(instance_inherited, "vkCreateDescriptorPool"));
    const auto inherited_destroy_pool = reinterpret_cast<PFN_vkDestroyDescriptorPool>(
        gdpa(instance_inherited, "vkDestroyDescriptorPool"));
    const auto inherited_allocate_sets = reinterpret_cast<PFN_vkAllocateDescriptorSets>(
        gdpa(instance_inherited, "vkAllocateDescriptorSets"));
    assert(inherited_create_pool && inherited_destroy_pool && inherited_allocate_sets);
    VkDescriptorSetLayout instance_layout{};
    assert(create_set_layout(instance_inherited, &empty_layout_info, nullptr,
        &instance_layout) == VK_SUCCESS && instance_layout);
    VkDescriptorPool instance_pool{};
    assert(inherited_create_pool(instance_inherited, &empty_pool_info, nullptr,
        &instance_pool) == VK_SUCCESS && instance_pool);
    allocate_info.descriptorPool = instance_pool;
    allocate_info.pSetLayouts = &instance_layout;
    VkDescriptorSet instance_set{};
    assert(inherited_allocate_sets(instance_inherited, &allocate_info, &instance_set) ==
        VK_SUCCESS && instance_set);
    destroy_set_layout(instance_inherited, instance_layout, nullptr);
    assert(reset_pool(instance_inherited, instance_pool, 0) == VK_SUCCESS);
    inherited_destroy_pool(instance_inherited, instance_pool, nullptr);
    assert(instance_state.callbacks_under_device_lock == 0);
    instance_state.lock_probe_device = VK_NULL_HANDLE;
    destroy_device_api(instance_inherited, nullptr);
    destroy_instance(inherited_instance, &instance_allocator);
    assert(instance_state.allocated == instance_state.freed);

    std::puts("PASS Vulkan descriptor pools/sets: maintenance1 quotas, duplicate pool sizes, batch rollback/retry, reset reuse, FREE bit/null frees, borrowed layouts, allocator inheritance and callbacks outside device lock");
}

struct view_stress_state {
    VkDevice device;
    PFN_vkCreateImageView create;
    PFN_vkDestroyImageView destroy;
    VkImageViewCreateInfo info;
    VkAllocationCallbacks allocator;
    HANDLE start;
    std::atomic<unsigned> allocated{0}, freed{0}, locked{0};
    std::atomic<unsigned> kept_count{0};
    VkImageView kept[4000]{};
    bool probe_lock = false;
};
static VKAPI_ATTR void *VKAPI_CALL view_stress_allocate(void *ctx, size_t size,
    size_t, VkSystemAllocationScope)
{
    auto *s = static_cast<view_stress_state *>(ctx);
    if (s->probe_lock && !osvgpu_vulkan_fixture_device_lock_available(s->device)) ++s->locked;
    ++s->allocated;
    return std::malloc(size);
}
static VKAPI_ATTR void VKAPI_CALL view_stress_free(void *ctx, void *ptr)
{
    auto *s = static_cast<view_stress_state *>(ctx);
    if (s->probe_lock && !osvgpu_vulkan_fixture_device_lock_available(s->device)) ++s->locked;
    ++s->freed;
    std::free(ptr);
}
static DWORD WINAPI view_stress_worker(void *ctx)
{
    auto *s = static_cast<view_stress_state *>(ctx);
    assert(WaitForSingleObject(s->start, 30000) == WAIT_OBJECT_0);
    for (unsigned i = 0; i < 1000; ++i) {
        VkImageView view{};
        assert(s->create(s->device, &s->info, &s->allocator, &view) == VK_SUCCESS && view);
        if (i % 2) s->destroy(s->device, view, nullptr);
        else s->kept[s->kept_count++] = view;
    }
    return 0;
}
static void test_concurrent_views(VkDevice device, VkImageViewCreateInfo info,
    PFN_vkCreateImageView create, PFN_vkDestroyImageView destroy,
    PFN_vkDestroyImage destroy_image, VkImage image)
{
    view_stress_state s{};
    s.device = device; s.info = info; s.create = create; s.destroy = destroy;
    s.allocator.pUserData = &s;
    s.allocator.pfnAllocation = view_stress_allocate;
    s.allocator.pfnFree = view_stress_free;
    s.start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(s.start);
    HANDLE workers[8]{};
    for (auto &worker : workers) {
        worker = CreateThread(nullptr, 0, view_stress_worker, &s, 0, nullptr);
        assert(worker);
    }
    assert(SetEvent(s.start));
    assert(WaitForMultipleObjects(8, workers, TRUE, 30000) == WAIT_OBJECT_0);
    for (auto worker : workers) CloseHandle(worker);
    CloseHandle(s.start);
    assert(s.allocated == 8000 && s.freed == 4000);
    s.probe_lock = true;
    // The image goes first; its views stay valid until the application
    // destroys them.
    destroy_image(device, image, nullptr);
    assert(s.freed == 4000 && s.kept_count == 4000);
    for (VkImageView view : s.kept) destroy(device, view, nullptr);
    assert(s.freed == s.allocated && s.locked == 0);
    std::puts("PASS concurrent image views: 8000 allocations, mixed destruction, image destroyed before 4000 views");
}

// View lifetimes on a graphics-capable profile, with a linear RGBA8 color
// attachment that the format query reports as supported.
static void test_graphics_view_lifetimes(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api, VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    fixture_graphics_capable = true;
    buffer_api_mode = true;
    api_resource_count = 0;
    const auto get_families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    const auto get_format = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    get_families(physical, &families, &family);
    assert(families == 1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    VkFormatProperties features{};
    get_format(physical, VK_FORMAT_R8G8B8A8_UNORM, &features);
    assert(features.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
#define DEVICE_PROC(variable, name) \
    const auto variable = reinterpret_cast<PFN_##name>(gdpa(device, #name)); assert(variable)
    DEVICE_PROC(create_image, vkCreateImage);
    DEVICE_PROC(destroy_image, vkDestroyImage);
    DEVICE_PROC(requirements_of, vkGetImageMemoryRequirements);
    DEVICE_PROC(allocate_memory, vkAllocateMemory);
    DEVICE_PROC(free_memory, vkFreeMemory);
    DEVICE_PROC(bind_image, vkBindImageMemory);
    DEVICE_PROC(create_view, vkCreateImageView);
    DEVICE_PROC(destroy_view, vkDestroyImageView);
#undef DEVICE_PROC
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {32, 24, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image{};
    assert(create_image(device, &info, nullptr, &image) == VK_SUCCESS && image);
    VkMemoryRequirements requirements{};
    requirements_of(device, image, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
        requirements.size, 0};
    VkDeviceMemory memory{};
    assert(allocate_memory(device, &allocation, nullptr, &memory) == VK_SUCCESS);
    assert(bind_image(device, image, memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = info.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    // Views outlive their image and keep their creation allocator.
    test_concurrent_views(device, view_info, create_view, destroy_view, destroy_image, image);
    free_memory(device, memory, nullptr);
    destroy_device_api(device, nullptr);
    buffer_api_mode = false;
    fixture_graphics_capable = false;
}

static void test_host_copy_capability_queries(VkPhysicalDevice physical)
{
    constexpr uint32_t canary = 0xcccccccc;
    VkImageLayout src[4] = {static_cast<VkImageLayout>(canary), static_cast<VkImageLayout>(canary),
        static_cast<VkImageLayout>(canary), static_cast<VkImageLayout>(canary)};
    VkImageLayout dst[4] = {static_cast<VkImageLayout>(canary), static_cast<VkImageLayout>(canary),
        static_cast<VkImageLayout>(canary), static_cast<VkImageLayout>(canary)};
    VkPhysicalDeviceHostImageCopyProperties host{};
    host.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES;
    host.copySrcLayoutCount = 0;
    host.pCopySrcLayouts = nullptr;
    host.copyDstLayoutCount = 0;
    host.pCopyDstLayouts = nullptr;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &host;
    osvgpu_vulkan_test_get_properties2(physical, &properties);
    // This mock reports the copy fix, so VK_EXT_host_image_copy is offered.
    assert(host.copySrcLayoutCount == 3 && host.copyDstLayoutCount == 3);
    assert(host.identicalMemoryTypeRequirements == VK_TRUE);
    for (uint32_t i = 0; i < VK_UUID_SIZE; ++i) assert(host.optimalTilingLayoutUUID[i] == 0);

    host.copySrcLayoutCount = 1; host.pCopySrcLayouts = src;
    host.copyDstLayoutCount = 2; host.pCopyDstLayouts = dst;
    osvgpu_vulkan_test_get_properties2(physical, &properties);
    assert(host.copySrcLayoutCount == 1 && host.copyDstLayoutCount == 2);
    assert(src[0] == VK_IMAGE_LAYOUT_GENERAL && src[1] == static_cast<VkImageLayout>(canary));
    assert(dst[0] == VK_IMAGE_LAYOUT_GENERAL && dst[1] == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
        dst[2] == static_cast<VkImageLayout>(canary));
    host.copySrcLayoutCount = 4; host.copyDstLayoutCount = 4;
    osvgpu_vulkan_test_get_properties2(physical, &properties);
    assert(host.copySrcLayoutCount == 3 && host.copyDstLayoutCount == 3);
    assert(src[0] == VK_IMAGE_LAYOUT_GENERAL && src[1] == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
        src[2] == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
        src[3] == static_cast<VkImageLayout>(canary));
    assert(dst[0] == VK_IMAGE_LAYOUT_GENERAL && dst[1] == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
        dst[2] == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
        dst[3] == static_cast<VkImageLayout>(canary));

    struct UnknownChain { VkStructureType sType; void *pNext; uint32_t value; } unknown{};
    unknown.sType = static_cast<VkStructureType>(0x7ffffffe);
    unknown.value = canary;
    host.pNext = &unknown;
    osvgpu_vulkan_test_get_properties2(physical, &properties);
    assert(host.pNext == &unknown && unknown.value == canary && unknown.sType == static_cast<VkStructureType>(0x7ffffffe));

    VkFormatProperties3 properties3{};
    properties3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
    VkFormatProperties2 format{};
    format.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
    format.pNext = &properties3;
    osvgpu_vulkan_test_get_format_properties2(physical, VK_FORMAT_R8_UNORM, &format);
    assert(properties3.linearTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT);
    assert(!(properties3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT));
    for (const VkFormat four_byte : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}) {
        osvgpu_vulkan_test_get_format_properties2(physical, four_byte, &format);
        assert(properties3.linearTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT);
    }
    osvgpu_vulkan_test_get_format_properties2(physical, VK_FORMAT_R8G8B8A8_SRGB, &format);
    assert(!(properties3.linearTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT));

    VkHostImageCopyDevicePerformanceQuery performance{};
    performance.sType = VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY;
    VkImageFormatProperties2 image_properties{};
    image_properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    image_properties.pNext = &performance;
    VkPhysicalDeviceImageFormatInfo2 info{};
    info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    info.format = VK_FORMAT_R8_UNORM;
    info.type = VK_IMAGE_TYPE_2D;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
    assert(osvgpu_vulkan_test_get_image_format_properties2(physical, &info, &image_properties) == VK_SUCCESS);
    assert(performance.optimalDeviceAccess && performance.identicalMemoryLayout);
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    assert(osvgpu_vulkan_test_get_image_format_properties2(physical, &info, &image_properties) == VK_SUCCESS);
    assert(performance.optimalDeviceAccess && !performance.identicalMemoryLayout);
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
    performance.optimalDeviceAccess = VK_TRUE;
    performance.identicalMemoryLayout = VK_TRUE;
    assert(osvgpu_vulkan_test_get_image_format_properties2(physical, &info, &image_properties) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    assert(!performance.optimalDeviceAccess && !performance.identicalMemoryLayout);
}

static void test_public_linear_images(PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, PFN_vkCreateDevice create_device_api,
    PFN_vkDestroyDevice destroy_device_api, VkInstance instance,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &device_info)
{
    const auto get_format = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
    const auto get_image_format = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    assert(get_format && get_image_format);
    VkFormatProperties format_props{};
    get_format(physical, VK_FORMAT_R8_UNORM, &format_props);
    assert(format_props.linearTilingFeatures == (VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) &&
        !format_props.optimalTilingFeatures);
    VkImageFormatProperties image_props{};
    assert(get_image_format(physical, VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, &image_props) == VK_SUCCESS &&
        image_props.maxMipLevels == 1 && image_props.maxArrayLayers == 1 &&
        image_props.sampleCounts == VK_SAMPLE_COUNT_1_BIT &&
        image_props.maxResourceSize == osvgpu_wddm_max_buffer_bytes);
    assert(get_image_format(physical, VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, 0,
        &image_props) == VK_SUCCESS);
    assert(get_image_format(physical, VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_STORAGE_BIT, 0,
        &image_props) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    assert(get_image_format(physical, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0,
        &image_props) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    assert(get_image_format(physical, VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0,
        &image_props) == VK_ERROR_FORMAT_NOT_SUPPORTED);

    buffer_api_mode = true;
    simulate_ranged_copy = true;
    api_resource_count = 0;
    api_expected_copy_index = 0;
    const api_expected_copy expected[] = {
        {0, 0, 8}, {10, 8, 8}, {20, 16, 8}, {30, 24, 8},
        {0, 24, 1}, {9, 2, 4}, {17, 10, 4}, {2, 4, 4}, {10, 12, 4},
        {2, 0, 2}, {0, 22, 2}, {10, 0, 2}, {0, 30, 2},
        {22, 20, 2}, {30, 24, 2}, {0, 0, 8}, {0, 28, 8},
        {0, 0, 8}, {8, 8, 8}, {16, 16, 8}, {24, 24, 8}, {0, 36, 1},
        {0, 0, 8}, {8, 8, 8}, {16, 16, 8}, {24, 24, 8},
        {0, 0, 8}, {0, 28, 8}
    };
    api_expected_copy_count = static_cast<UINT>(sizeof(expected) / sizeof(expected[0]));
    assert(api_expected_copy_count == 28);
    std::memcpy(api_expected_copies, expected, sizeof(expected));
    trace.clear();
    VkDevice device{};
    assert(create_device_api(physical, &device_info, nullptr, &device) == VK_SUCCESS && device);
    const auto create_buffer = reinterpret_cast<PFN_vkCreateBuffer>(gdpa(device, "vkCreateBuffer"));
    const auto destroy_buffer = reinterpret_cast<PFN_vkDestroyBuffer>(gdpa(device, "vkDestroyBuffer"));
    const auto get_buffer_req = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
        gdpa(device, "vkGetBufferMemoryRequirements"));
    const auto allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(gdpa(device, "vkAllocateMemory"));
    const auto free_memory = reinterpret_cast<PFN_vkFreeMemory>(gdpa(device, "vkFreeMemory"));
    const auto bind_buffer = reinterpret_cast<PFN_vkBindBufferMemory>(gdpa(device, "vkBindBufferMemory"));
    const auto map_memory = reinterpret_cast<PFN_vkMapMemory>(gdpa(device, "vkMapMemory"));
    const auto unmap_memory = reinterpret_cast<PFN_vkUnmapMemory>(gdpa(device, "vkUnmapMemory"));
    const auto create_image = reinterpret_cast<PFN_vkCreateImage>(gdpa(device, "vkCreateImage"));
    const auto destroy_image = reinterpret_cast<PFN_vkDestroyImage>(gdpa(device, "vkDestroyImage"));
    const auto create_image_view = reinterpret_cast<PFN_vkCreateImageView>(
        gdpa(device, "vkCreateImageView"));
    const auto destroy_image_view = reinterpret_cast<PFN_vkDestroyImageView>(
        gdpa(device, "vkDestroyImageView"));
    const auto get_image_req = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
        gdpa(device, "vkGetImageMemoryRequirements"));
#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
    const auto get_device_image_requirements = reinterpret_cast<PFN_vkGetDeviceImageMemoryRequirements>(
        gdpa(device, "vkGetDeviceImageMemoryRequirements"));
    const auto get_device_image_requirements_khr = reinterpret_cast<PFN_vkGetDeviceImageMemoryRequirementsKHR>(
        gdpa(device, "vkGetDeviceImageMemoryRequirementsKHR"));
#endif
    const auto bind_image = reinterpret_cast<PFN_vkBindImageMemory>(gdpa(device, "vkBindImageMemory"));
    const auto get_image_req2 = reinterpret_cast<PFN_vkGetImageMemoryRequirements2KHR>(gdpa(device, "vkGetImageMemoryRequirements2KHR"));
    const auto get_sparse_req2 = reinterpret_cast<PFN_vkGetImageSparseMemoryRequirements2KHR>(gdpa(device, "vkGetImageSparseMemoryRequirements2KHR"));
    const auto get_sparse_req = reinterpret_cast<PFN_vkGetImageSparseMemoryRequirements>(gdpa(device, "vkGetImageSparseMemoryRequirements"));
    const auto bind_image2 = reinterpret_cast<PFN_vkBindImageMemory2KHR>(gdpa(device, "vkBindImageMemory2KHR"));
    assert(get_image_req2 && get_sparse_req2 && get_sparse_req && bind_image2 &&
        gipa(instance, "vkGetImageSparseMemoryRequirements") ==
            reinterpret_cast<PFN_vkVoidFunction>(get_sparse_req));
    const auto get_layout = reinterpret_cast<PFN_vkGetImageSubresourceLayout>(
        gdpa(device, "vkGetImageSubresourceLayout"));
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(gdpa(device, "vkCreateCommandPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(gdpa(device, "vkDestroyCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(device, "vkAllocateCommandBuffers"));
    const auto free_commands = reinterpret_cast<PFN_vkFreeCommandBuffers>(
        gdpa(device, "vkFreeCommandBuffers"));
    const auto begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(gdpa(device, "vkBeginCommandBuffer"));
    const auto end = reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(device, "vkEndCommandBuffer"));
    const auto reset = reinterpret_cast<PFN_vkResetCommandBuffer>(gdpa(device, "vkResetCommandBuffer"));
    const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(
        gdpa(device, "vkCmdPipelineBarrier"));
    const auto copy_buffer_to_image = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(
        gdpa(device, "vkCmdCopyBufferToImage"));
    const auto copy_image_to_buffer = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
        gdpa(device, "vkCmdCopyImageToBuffer"));
    const auto copy_image = reinterpret_cast<PFN_vkCmdCopyImage>(gdpa(device, "vkCmdCopyImage"));
    // This device did not enable VK_EXT_host_image_copy; the instance lookup
    // still returns the commands of an available extension.
    assert(!gipa(instance, "vkTransitionImageLayout") &&
        gipa(instance, "vkTransitionImageLayoutEXT") &&
        !gdpa(device, "vkTransitionImageLayout") &&
        !gdpa(device, "vkTransitionImageLayoutEXT"));
    const auto transition_core = osvgpu_vulkan_fixture_transition_image_layout;
    const auto transition_ext = osvgpu_vulkan_fixture_transition_image_layout;

    const PFN_vkCmdBlitImage blit_image = osvgpu_vulkan_fixture_cmd_blit_image;
    // This device did not enable VK_KHR_copy_commands2; the instance lookup
    // still returns the commands of an available extension.
    assert(!gipa(instance, "vkCmdCopyBufferToImage2") &&
        gipa(instance, "vkCmdCopyBufferToImage2KHR") &&
        !gipa(instance, "vkCmdCopyImageToBuffer2") &&
        gipa(instance, "vkCmdCopyImageToBuffer2KHR") &&
        !gdpa(device, "vkCmdCopyBufferToImage2") &&
        !gdpa(device, "vkCmdCopyBufferToImage2KHR") &&
        !gdpa(device, "vkCmdCopyImageToBuffer2") &&
        !gdpa(device, "vkCmdCopyImageToBuffer2KHR"));
    assert(!gipa(instance, "vkCmdCopyImage2") && gipa(instance, "vkCmdCopyImage2KHR") &&
        !gdpa(device, "vkCmdCopyImage2") && !gdpa(device, "vkCmdCopyImage2KHR"));
    assert(!gipa(instance, "vkGetImageSubresourceLayout2") &&
        !gipa(instance, "vkGetImageSubresourceLayout2KHR") &&
        gipa(instance, "vkGetImageSubresourceLayout2EXT") &&
        !gdpa(device, "vkGetImageSubresourceLayout2") &&
        !gdpa(device, "vkGetImageSubresourceLayout2KHR") &&
        !gdpa(device, "vkGetImageSubresourceLayout2EXT"));
    assert(!gipa(instance, "vkGetDeviceImageSubresourceLayout") &&
        !gipa(instance, "vkGetDeviceImageSubresourceLayoutKHR") &&
        !gdpa(device, "vkGetDeviceImageSubresourceLayout") &&
        !gdpa(device, "vkGetDeviceImageSubresourceLayoutKHR"));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(device, "vkGetDeviceQueue"));
    const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(gdpa(device, "vkQueueSubmit"));
    assert(create_buffer && destroy_buffer && get_buffer_req && allocate_memory && free_memory &&
        bind_buffer && map_memory && unmap_memory && create_image && destroy_image &&
        create_image_view && destroy_image_view &&
        get_image_req && bind_image && get_layout && create_pool && destroy_pool &&
        allocate_commands && free_commands && begin && end && reset && barrier &&
        copy_buffer_to_image && copy_image_to_buffer && copy_image && blit_image && get_queue && submit);
    const char *core_names[] = {"vkCreateImage", "vkDestroyImage", "vkCreateImageView",
        "vkDestroyImageView", "vkGetImageMemoryRequirements",
        "vkBindImageMemory", "vkGetImageSubresourceLayout", "vkCmdCopyBufferToImage",
        "vkCmdCopyImageToBuffer", "vkCmdCopyImage", "vkCmdBlitImage"};
    for (const char *name : core_names) assert(gipa(instance, name) == gdpa(device, name));

    device_allocator_state image_allocator_state{};
    VkAllocationCallbacks image_allocator{};
    image_allocator.pUserData = &image_allocator_state;
    image_allocator.pfnAllocation = device_allocate;
    image_allocator.pfnFree = device_free;
    // Host transitions are exercised only through the private fixture entry
    // point. The public EXT profile remains unadvertised until capabilities exist.
    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {8, 4, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    image_info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImage view_compatible_image{};
    assert(create_image(device, &image_info, &image_allocator, &view_compatible_image) == VK_SUCCESS &&
        view_compatible_image);
    VkImageViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = view_compatible_image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = VK_FORMAT_R8_UNORM;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView image_view{};
    assert(create_image_view(device, &view_info, nullptr, &image_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !image_view);
    VkMemoryRequirements view_req{};
    get_image_req(device, view_compatible_image, &view_req);
    VkMemoryAllocateInfo view_alloc{};
    view_alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    view_alloc.allocationSize = view_req.size;
    view_alloc.memoryTypeIndex = 0;
    VkDeviceMemory view_memory{};
    assert(allocate_memory(device, &view_alloc, nullptr, &view_memory) == VK_SUCCESS);
    assert(bind_image(device, view_compatible_image, view_memory, 0) == VK_SUCCESS);
    view_info.components = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
        VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
    const UINT view_allocations_before = image_allocator_state.allocated;
    assert(create_image_view(device, &view_info, &image_allocator, &image_view) == VK_SUCCESS &&
        image_view && image_allocator_state.allocated == view_allocations_before + 1);
    VkImageViewCreateInfo array_view_info = view_info;
    array_view_info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    array_view_info.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
    array_view_info.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    VkImageView array_view{};
    const UINT array_view_allocations_before = image_allocator_state.allocated;
    const UINT array_view_frees_before = image_allocator_state.freed;
    assert(create_image_view(device, &array_view_info, &image_allocator, &array_view) ==
        VK_SUCCESS && array_view &&
        image_allocator_state.allocated == array_view_allocations_before + 1);
    destroy_image_view(device, array_view, &image_allocator);
    assert(image_allocator_state.freed == array_view_frees_before + 1);
    assert(gipa(instance, "vkCreateImageView") == gdpa(device, "vkCreateImageView") &&
        gipa(instance, "vkDestroyImageView") == gdpa(device, "vkDestroyImageView"));
    VkDevice other_device{};
    assert(create_device_api(physical, &device_info, nullptr, &other_device) ==
        VK_SUCCESS && other_device);
    const auto other_create_image_view = reinterpret_cast<PFN_vkCreateImageView>(
        gdpa(other_device, "vkCreateImageView"));
    const auto other_destroy_image_view = reinterpret_cast<PFN_vkDestroyImageView>(
        gdpa(other_device, "vkDestroyImageView"));
    assert(other_create_image_view && other_destroy_image_view);
    VkImageView foreign_view{};
    assert(other_create_image_view(other_device, &view_info, nullptr, &foreign_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !foreign_view);
    other_destroy_image_view(other_device, image_view, nullptr);
    destroy_device_api(other_device, nullptr);

    VkImageView failed_view = reinterpret_cast<VkImageView>(static_cast<uintptr_t>(1));
    VkImageViewCreateInfo bad_view_info = view_info;
    bad_view_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_INITIALIZATION_FAILED && !failed_view);
    bad_view_info = view_info;
    bad_view_info.components.r = static_cast<VkComponentSwizzle>(999);
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    bad_view_info.components.r = VK_COMPONENT_SWIZZLE_ZERO;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    bad_view_info = view_info;
    bad_view_info.viewType = VK_IMAGE_VIEW_TYPE_1D;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    bad_view_info = view_info;
    bad_view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    bad_view_info = view_info;
    bad_view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    bad_view_info = view_info;
    bad_view_info.subresourceRange.baseMipLevel = 1;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    bad_view_info = view_info;
    bad_view_info.subresourceRange.layerCount = 2;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    bad_view_info = view_info;
    bad_view_info.image = VK_NULL_HANDLE;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !failed_view);
    // A structure the device does not support is skipped; a loop is refused.
    layer_private_create_info view_layer{layer_private_stype, nullptr, 0x77};
    bad_view_info = view_info;
    bad_view_info.pNext = &view_layer;
    VkImageView chained_view{};
    assert(create_image_view(device, &bad_view_info, &image_allocator, &chained_view) ==
        VK_SUCCESS && chained_view);
    destroy_image_view(device, chained_view, &image_allocator);
    assert(view_layer.sType == layer_private_stype && !view_layer.pNext);
    view_layer.pNext = &view_layer;
    assert(create_image_view(device, &bad_view_info, nullptr, &failed_view) ==
        VK_ERROR_INITIALIZATION_FAILED && !failed_view);
    VkImageCreateInfo chained_image_info = image_info;
    layer_private_create_info image_layer{layer_private_stype, nullptr, 0x78};
    chained_image_info.pNext = &image_layer;
    VkImage chained_image{};
    assert(create_image(device, &chained_image_info, &image_allocator, &chained_image) ==
        VK_SUCCESS && chained_image);
    destroy_image(device, chained_image, &image_allocator);
    assert(chained_image_info.pNext == &image_layer && image_layer.sType == layer_private_stype);
    image_layer.pNext = &image_layer;
    chained_image = reinterpret_cast<VkImage>(static_cast<uintptr_t>(1));
    assert(create_image(device, &chained_image_info, &image_allocator, &chained_image) !=
        VK_SUCCESS && !chained_image);
    VkAllocationCallbacks invalid_view_allocator = image_allocator;
    invalid_view_allocator.pfnFree = nullptr;
    assert(create_image_view(device, &view_info, &invalid_view_allocator, &failed_view) ==
        VK_ERROR_INITIALIZATION_FAILED && !failed_view);
    device_allocation_fail_countdown = 0;
    assert(create_image_view(device, &view_info, &image_allocator, &failed_view) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !failed_view);
    device_allocation_fail_countdown = -1;

    destroy_image_view(device, image_view, &image_allocator);
    destroy_image(device, view_compatible_image, nullptr);
    free_memory(device, view_memory, nullptr);
    assert(image_allocator_state.allocated == image_allocator_state.freed + 1);
    std::puts("PASS public vkCreateImageView: sampled fixture image, dispatch, ownership, type/format/range validation and OOM");
    image_info.usage &= ~VK_IMAGE_USAGE_SAMPLED_BIT;
    device_allocation_fail_countdown = 0;
    VkImage failed_image{};
    assert(create_image(device, &image_info, &image_allocator, &failed_image) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !failed_image);
    device_allocation_fail_countdown = -1;
    VkImage source_image{};
    assert(create_image(device, &image_info, &image_allocator, &source_image) == VK_SUCCESS &&
        source_image);
    image_info.flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
        VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
    VkImage sparse_image{};
    assert(create_image(device, &image_info, nullptr, &sparse_image) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !sparse_image);
    image_info.flags = 0;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage destination_image{};
    assert(create_image(device, &image_info, &image_allocator, &destination_image) == VK_SUCCESS &&
        destination_image);
    VkImageSparseMemoryRequirementsInfo2 sparse_info{};
    sparse_info.sType = VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2;
    sparse_info.image = source_image;
    VkSparseImageMemoryRequirements2 sparse_results[2]{};
    std::memset(sparse_results, 0xa5, sizeof(sparse_results));
    uint32_t sparse_count = 2;
    get_sparse_req2(device, &sparse_info, &sparse_count, sparse_results);
    assert(sparse_count == 0);
    VkSparseImageMemoryRequirements core_sparse_results[2]{};
    std::memset(core_sparse_results, 0x5a, sizeof(core_sparse_results));
    sparse_count = 2;
    get_sparse_req(device, source_image, &sparse_count, core_sparse_results);
    assert(sparse_count == 0);
    for (const auto &item : core_sparse_results) {
        const auto *bytes = reinterpret_cast<const unsigned char *>(&item);
        for (size_t i = 0; i < sizeof(item); ++i) assert(bytes[i] == 0x5a);
    }
    sparse_count = 9;
    get_sparse_req(device, source_image, &sparse_count, nullptr);
    assert(sparse_count == 0);
    for (const auto &item : sparse_results) {
        const auto *bytes = reinterpret_cast<const unsigned char *>(&item);
        for (size_t i = 0; i < sizeof(item); ++i) assert(bytes[i] == 0xa5);
    }
    sparse_count = 2;
    get_sparse_req2(device, &sparse_info, &sparse_count, nullptr);
    assert(sparse_count == 0);
    VkMemoryRequirements source_image_req{}, destination_image_req{};
    get_image_req(device, source_image, &source_image_req);
#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
    assert(get_device_image_requirements && get_device_image_requirements_khr);
    VkDeviceImageMemoryRequirements device_image_info{};
    device_image_info.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS;
    device_image_info.pCreateInfo = &image_info;
    VkMemoryDedicatedRequirements image_dedicated{};
    image_dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
    VkMemoryRequirements2 queried_image{};
    queried_image.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    queried_image.pNext = &image_dedicated;
    get_device_image_requirements(device, &device_image_info, &queried_image);
    assert(queried_image.memoryRequirements.size == source_image_req.size &&
        queried_image.memoryRequirements.alignment == source_image_req.alignment &&
        queried_image.memoryRequirements.memoryTypeBits == source_image_req.memoryTypeBits &&
        !image_dedicated.prefersDedicatedAllocation &&
        !image_dedicated.requiresDedicatedAllocation);
    VkMemoryRequirements2 queried_image_khr{};
    queried_image_khr.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    get_device_image_requirements_khr(device, &device_image_info, &queried_image_khr);
    assert(queried_image_khr.memoryRequirements.size == source_image_req.size &&
        queried_image_khr.memoryRequirements.alignment == source_image_req.alignment &&
        queried_image_khr.memoryRequirements.memoryTypeBits == source_image_req.memoryTypeBits);
    VkBaseInStructure invalid_image_tail{};
    invalid_image_tail.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    device_image_info.pNext = &invalid_image_tail;
    queried_image.memoryRequirements = {99, 99, 99};
    get_device_image_requirements(device, &device_image_info, &queried_image);
    assert(!queried_image.memoryRequirements.size && !queried_image.memoryRequirements.alignment &&
        !queried_image.memoryRequirements.memoryTypeBits);
    device_image_info.pNext = nullptr;
    VkImageCreateInfo rejected_image_info = image_info;
    rejected_image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    device_image_info.pCreateInfo = &rejected_image_info;
    get_device_image_requirements(device, &device_image_info, &queried_image);
    assert(!queried_image.memoryRequirements.size);
    device_image_info.pCreateInfo = &image_info;
#endif
    VkImageMemoryRequirementsInfo2 image_req_info{};
    image_req_info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
    image_req_info.image = source_image;
    VkMemoryRequirements2 image_req2{};
    image_req2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    image_req2.pNext = nullptr;
    get_image_req2(device, &image_req_info, &image_req2);
    assert(image_req2.memoryRequirements.size == source_image_req.size &&
        image_req2.memoryRequirements.alignment == source_image_req.alignment &&
        image_req2.memoryRequirements.memoryTypeBits == source_image_req.memoryTypeBits);
    get_image_req(device, destination_image, &destination_image_req);
    assert(source_image_req.size == 4096 && destination_image_req.size == 4096 &&
        source_image_req.alignment == 4096 && source_image_req.memoryTypeBits == 1);
    VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout layout{};
    get_layout(device, source_image, &subresource, &layout);
    assert(layout.offset == 0 && layout.rowPitch == 8 && layout.size == 32 &&
        layout.arrayPitch == 32 && layout.depthPitch == 32);

    VkImageCreateInfo one_d_info = image_info;
    one_d_info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    one_d_info.imageType = VK_IMAGE_TYPE_1D;
    one_d_info.extent = {8, 1, 1};
    one_d_info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    VkImage one_d_image{};
    assert(create_image(device, &one_d_info, nullptr, &one_d_image) == VK_SUCCESS && one_d_image);
    VkImageViewCreateInfo one_d_view_info{};
    one_d_view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    one_d_view_info.image = one_d_image;
    one_d_view_info.viewType = VK_IMAGE_VIEW_TYPE_1D;
    one_d_view_info.format = VK_FORMAT_R8_UNORM;
    one_d_view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView device_teardown_view{};
    VkMemoryRequirements one_d_req{};
    get_image_req(device, one_d_image, &one_d_req);
#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
    VkDeviceImageMemoryRequirements one_d_device_info{};
    one_d_device_info.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS;
    one_d_device_info.pCreateInfo = &one_d_info;
    VkMemoryRequirements2 queried_one_d{};
    queried_one_d.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    get_device_image_requirements(device, &one_d_device_info, &queried_one_d);
    assert(queried_one_d.memoryRequirements.size == one_d_req.size &&
        queried_one_d.memoryRequirements.alignment == one_d_req.alignment &&
        queried_one_d.memoryRequirements.memoryTypeBits == one_d_req.memoryTypeBits);
    VkImageCreateInfo rejected_one_d_info = one_d_info;
    rejected_one_d_info.usage = VK_IMAGE_USAGE_STORAGE_BIT;
    one_d_device_info.pCreateInfo = &rejected_one_d_info;
    get_device_image_requirements(device, &one_d_device_info, &queried_one_d);
    assert(!queried_one_d.memoryRequirements.size);
    one_d_device_info.pCreateInfo = &one_d_info;
#endif
    assert(one_d_req.size == 4096 && one_d_req.alignment == 4096 && one_d_req.memoryTypeBits == 1);
    VkSubresourceLayout one_d_layout{};
    get_layout(device, one_d_image, &subresource, &one_d_layout);
    assert(one_d_layout.rowPitch == 8 && one_d_layout.size == 8);

    // Private fixture parity only. Production dispatch is withheld because
    // this profile does not advertise Vulkan 1.4 or the relevant extensions.
    struct UnknownOutput { VkStructureType sType; void *pNext; uint64_t value; };
    UnknownOutput untouched_chain{static_cast<VkStructureType>(0x7ffffffe), nullptr, 0x12345678};
    VkImageSubresource2 subresource2{};
    subresource2.sType = VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2;
    subresource2.imageSubresource = subresource;
    VkSubresourceLayout2 layout2{};
    layout2.sType = VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2;
    layout2.pNext = &untouched_chain;
    osvgpu_vulkan_fixture_get_image_subresource_layout2(device, one_d_image,
        &subresource2, &layout2);
    assert(layout2.subresourceLayout.offset == one_d_layout.offset &&
        layout2.subresourceLayout.rowPitch == one_d_layout.rowPitch &&
        layout2.subresourceLayout.size == one_d_layout.size &&
        layout2.subresourceLayout.arrayPitch == one_d_layout.arrayPitch &&
        layout2.subresourceLayout.depthPitch == one_d_layout.depthPitch &&
        layout2.pNext == &untouched_chain && untouched_chain.value == 0x12345678);

    VkSubresourceLayout source_layout{};
    get_layout(device, source_image, &subresource, &source_layout);
    subresource2.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    layout2.subresourceLayout = {};
    osvgpu_vulkan_fixture_get_image_subresource_layout2(device, source_image,
        &subresource2, &layout2);
    assert(layout2.subresourceLayout.offset == source_layout.offset &&
        layout2.subresourceLayout.rowPitch == source_layout.rowPitch &&
        layout2.subresourceLayout.size == source_layout.size &&
        layout2.subresourceLayout.arrayPitch == source_layout.arrayPitch &&
        layout2.subresourceLayout.depthPitch == source_layout.depthPitch &&
        layout2.pNext == &untouched_chain && untouched_chain.value == 0x12345678);

    const VkSubresourceLayout empty_layout{};
    subresource2.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    layout2.subresourceLayout = source_layout;
    osvgpu_vulkan_fixture_get_image_subresource_layout2(device, source_image,
        &subresource2, &layout2);
    assert(!std::memcmp(&layout2.subresourceLayout, &empty_layout, sizeof(empty_layout)) &&
        layout2.pNext == &untouched_chain && untouched_chain.value == 0x12345678);
    subresource2.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0};
    layout2.subresourceLayout = source_layout;
    osvgpu_vulkan_fixture_get_image_subresource_layout2(device, source_image,
        &subresource2, &layout2);
    assert(!std::memcmp(&layout2.subresourceLayout, &empty_layout, sizeof(empty_layout)) &&
        layout2.pNext == &untouched_chain);
    subresource2.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1};
    layout2.subresourceLayout = source_layout;
    osvgpu_vulkan_fixture_get_image_subresource_layout2(device, source_image,
        &subresource2, &layout2);
    assert(!std::memcmp(&layout2.subresourceLayout, &empty_layout, sizeof(empty_layout)) &&
        layout2.pNext == &untouched_chain);
    subresource2.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    subresource2.pNext = &untouched_chain;
    layout2.subresourceLayout = source_layout;
    osvgpu_vulkan_fixture_get_image_subresource_layout2(device, source_image,
        &subresource2, &layout2);
    assert(!std::memcmp(&layout2.subresourceLayout, &empty_layout, sizeof(empty_layout)) &&
        layout2.pNext == &untouched_chain && untouched_chain.value == 0x12345678);

    VkDeviceImageSubresourceInfo device_subresource_info{};
    device_subresource_info.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_SUBRESOURCE_INFO;
    device_subresource_info.pCreateInfo = &image_info;
    device_subresource_info.pSubresource = &subresource2;
    subresource2.pNext = nullptr;
    VkSubresourceLayout2 queried_layout{};
    queried_layout.sType = VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2;
    queried_layout.pNext = &untouched_chain;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &device_subresource_info, &queried_layout);
    assert(queried_layout.subresourceLayout.offset == layout.offset &&
        queried_layout.subresourceLayout.rowPitch == layout.rowPitch &&
        queried_layout.subresourceLayout.size == layout.size &&
        queried_layout.subresourceLayout.arrayPitch == layout.arrayPitch &&
        queried_layout.subresourceLayout.depthPitch == layout.depthPitch &&
        queried_layout.pNext == &untouched_chain && untouched_chain.value == 0x12345678);
    VkSubresourceLayout2KHR queried_layout_khr{};
    queried_layout_khr.sType = VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_KHR;
    queried_layout_khr.pNext = &untouched_chain;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout_khr(device,
        reinterpret_cast<const VkDeviceImageSubresourceInfoKHR *>(&device_subresource_info),
        &queried_layout_khr);
    assert(!std::memcmp(&queried_layout_khr.subresourceLayout,
        &queried_layout.subresourceLayout, sizeof(VkSubresourceLayout)) &&
        queried_layout_khr.pNext == &untouched_chain);
    device_subresource_info.pCreateInfo = &one_d_info;
    queried_layout.subresourceLayout = {};
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &device_subresource_info, &queried_layout);
    assert(queried_layout.subresourceLayout.offset == one_d_layout.offset &&
        queried_layout.subresourceLayout.rowPitch == one_d_layout.rowPitch &&
        queried_layout.subresourceLayout.size == one_d_layout.size &&
        queried_layout.subresourceLayout.arrayPitch == one_d_layout.arrayPitch &&
        queried_layout.subresourceLayout.depthPitch == one_d_layout.depthPitch);
    queried_layout_khr.subresourceLayout = {};
    osvgpu_vulkan_fixture_get_device_image_subresource_layout_khr(device,
        reinterpret_cast<const VkDeviceImageSubresourceInfoKHR *>(&device_subresource_info),
        &queried_layout_khr);
    assert(!std::memcmp(&queried_layout_khr.subresourceLayout,
        &queried_layout.subresourceLayout, sizeof(VkSubresourceLayout)));
    device_subresource_info.pCreateInfo = &image_info;

    VkSubresourceHostMemcpySize queried_host_size{};
    queried_host_size.sType = VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE;
    queried_host_size.size = ~VkDeviceSize{0};
    untouched_chain.pNext = &queried_host_size;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &device_subresource_info, &queried_layout);
    assert(queried_host_size.size == layout.size &&
        queried_layout.pNext == &untouched_chain && untouched_chain.pNext == &queried_host_size &&
        untouched_chain.value == 0x12345678);
    untouched_chain.pNext = nullptr;

    VkDeviceImageSubresourceInfo invalid_device_info = device_subresource_info;
    invalid_device_info.pNext = &untouched_chain;
    queried_layout.subresourceLayout = layout;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &invalid_device_info, &queried_layout);
    assert(!std::memcmp(&queried_layout.subresourceLayout, &empty_layout, sizeof(empty_layout)) &&
        queried_layout.pNext == &untouched_chain);
    invalid_device_info = device_subresource_info;
    invalid_device_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    queried_layout.subresourceLayout = layout;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &invalid_device_info, &queried_layout);
    assert(!std::memcmp(&queried_layout.subresourceLayout, &empty_layout, sizeof(empty_layout)));
    invalid_device_info = device_subresource_info;
    VkImageCreateInfo invalid_layout_create = image_info;
    invalid_layout_create.format = VK_FORMAT_R8G8B8A8_SRGB;
    invalid_device_info.pCreateInfo = &invalid_layout_create;
    queried_layout.subresourceLayout = layout;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &invalid_device_info, &queried_layout);
    assert(!std::memcmp(&queried_layout.subresourceLayout, &empty_layout, sizeof(empty_layout)));
    invalid_device_info = device_subresource_info;
    VkImageSubresource2 invalid_layout_subresource = subresource2;
    invalid_layout_subresource.imageSubresource.mipLevel = 1;
    invalid_device_info.pSubresource = &invalid_layout_subresource;
    queried_layout.subresourceLayout = layout;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &invalid_device_info, &queried_layout);
    assert(!std::memcmp(&queried_layout.subresourceLayout, &empty_layout, sizeof(empty_layout)));
    invalid_layout_subresource = subresource2;
    invalid_layout_subresource.pNext = &untouched_chain;
    invalid_device_info.pSubresource = &invalid_layout_subresource;
    queried_layout.subresourceLayout = layout;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &invalid_device_info, &queried_layout);
    assert(!std::memcmp(&queried_layout.subresourceLayout, &empty_layout, sizeof(empty_layout)));
    queried_layout.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    queried_layout.subresourceLayout = layout;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device,
        &device_subresource_info, &queried_layout);
    assert(!std::memcmp(&queried_layout.subresourceLayout, &empty_layout, sizeof(empty_layout)));
    queried_layout.sType = VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2;
    queried_layout.subresourceLayout = layout;
    osvgpu_vulkan_fixture_get_device_image_subresource_layout(device, nullptr, &queried_layout);
    assert(!std::memcmp(&queried_layout.subresourceLayout, &empty_layout, sizeof(empty_layout)));

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = 40;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer source_buffer{}, destination_buffer{};
    assert(create_buffer(device, &buffer_info, nullptr, &source_buffer) == VK_SUCCESS && source_buffer);
    VkBufferCreateInfo destination_buffer_info = buffer_info;
    destination_buffer_info.size = 80;
    assert(create_buffer(device, &destination_buffer_info, nullptr, &destination_buffer) == VK_SUCCESS && destination_buffer);
    VkMemoryRequirements source_buffer_req{}, destination_buffer_req{};
    get_buffer_req(device, source_buffer, &source_buffer_req);
    get_buffer_req(device, destination_buffer, &destination_buffer_req);
    assert(source_buffer_req.size == 4096 && destination_buffer_req.size == 4096);
    const auto alloc = [&](VkDeviceSize bytes) {
        VkMemoryAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        info.allocationSize = bytes;
        info.memoryTypeIndex = 0;
        VkDeviceMemory memory{};
        assert(allocate_memory(device, &info, nullptr, &memory) == VK_SUCCESS && memory);
        return memory;
    };
    VkDeviceMemory source_buffer_memory = alloc(source_buffer_req.size);
    VkDeviceMemory destination_buffer_memory = alloc(destination_buffer_req.size);
    VkDeviceMemory source_image_memory = alloc(source_image_req.size * 2);
    VkDeviceMemory undersized_image_memory = alloc(source_image_req.size - 1);
    VkDeviceMemory destination_image_memory = alloc(destination_image_req.size);
    VkDeviceMemory one_d_memory = alloc(one_d_req.size);
    assert(bind_buffer(device, source_buffer, source_buffer_memory, 0) == VK_SUCCESS);
    assert(bind_buffer(device, destination_buffer, destination_buffer_memory, 0) == VK_SUCCESS);
    // Recorder-only descriptor-buffer binding uses a registered address from a
    // genuinely created and memory-bound resource buffer. It does not expose
    // buffer-device-address or descriptor-buffer capability through dispatch.
    VkBufferCreateInfo descriptor_buffer_info{};
    descriptor_buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    descriptor_buffer_info.size = 4096;
    descriptor_buffer_info.usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
    descriptor_buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer descriptor_buffer{};
    assert(create_buffer(device, &descriptor_buffer_info, nullptr, &descriptor_buffer) ==
        VK_SUCCESS && descriptor_buffer);
    VkMemoryRequirements descriptor_memory_requirements{};
    get_buffer_req(device, descriptor_buffer, &descriptor_memory_requirements);
    VkDeviceMemory descriptor_memory = alloc(descriptor_memory_requirements.size);
    assert(bind_buffer(device, descriptor_buffer, descriptor_memory, 0) == VK_SUCCESS);
    VkDevice descriptor_foreign_device{};
    assert(create_device_api(physical, &device_info, nullptr, &descriptor_foreign_device) == VK_SUCCESS);
    VkBuffer descriptor_foreign_buffer{};
    assert(create_buffer(descriptor_foreign_device, &descriptor_buffer_info, nullptr,
        &descriptor_foreign_buffer) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_register_descriptor_buffer_address(device, descriptor_foreign_buffer) == 0);
    destroy_buffer(descriptor_foreign_device, descriptor_foreign_buffer, nullptr);
    destroy_device_api(descriptor_foreign_device, nullptr);
    const VkDeviceAddress descriptor_address =
        osvgpu_vulkan_fixture_register_descriptor_buffer_address(device, descriptor_buffer);
    assert(descriptor_address && (descriptor_address & 255u) == 0);
    VkDescriptorSetLayoutBinding descriptor_binding{};
    descriptor_binding.binding = 0;
    descriptor_binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    descriptor_binding.descriptorCount = 1;
    descriptor_binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo descriptor_layout_info{};
    descriptor_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    descriptor_layout_info.bindingCount = 1;
    descriptor_layout_info.pBindings = &descriptor_binding;
    const auto create_set_layout = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
        gdpa(device, "vkCreateDescriptorSetLayout"));
    const auto destroy_set_layout = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
        gdpa(device, "vkDestroyDescriptorSetLayout"));
    const auto create_pipeline_layout = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        gdpa(device, "vkCreatePipelineLayout"));
    const auto destroy_pipeline_layout = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        gdpa(device, "vkDestroyPipelineLayout"));
    VkDescriptorSetLayout descriptor_layout{};
    assert(create_set_layout(device, &descriptor_layout_info, nullptr, &descriptor_layout) ==
        VK_SUCCESS && descriptor_layout);
    VkDeviceSize descriptor_sizes[VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT + 1]{};
    descriptor_sizes[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] = 16;
    VkDeviceSize descriptor_layout_size = 0, descriptor_binding_offset = 0;
    assert(osvgpu_vulkan_fixture_descriptor_buffer_layout(descriptor_layout,
        descriptor_sizes, &descriptor_layout_size, 0, &descriptor_binding_offset) &&
        descriptor_layout_size == 16 && descriptor_binding_offset == 0);
    VkPipelineLayoutCreateInfo descriptor_pipeline_info{};
    descriptor_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    descriptor_pipeline_info.setLayoutCount = 1;
    descriptor_pipeline_info.pSetLayouts = &descriptor_layout;
    VkPipelineLayout descriptor_pipeline{};
    assert(create_pipeline_layout(device, &descriptor_pipeline_info, nullptr,
        &descriptor_pipeline) == VK_SUCCESS && descriptor_pipeline);
    destroy_set_layout(device, descriptor_layout, nullptr);
    VkDescriptorBufferBindingInfoEXT descriptor_binding_info{};
    descriptor_binding_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT;
    descriptor_binding_info.address = descriptor_address;
    descriptor_binding_info.usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
    const uint32_t descriptor_index = 0;
    const VkDeviceSize descriptor_offset = 256;
    VkCommandPool descriptor_command_pool{};
    const auto reset_descriptor_command_pool = reinterpret_cast<PFN_vkResetCommandPool>(
        gdpa(device, "vkResetCommandPool"));
    VkCommandPoolCreateInfo descriptor_command_pool_info{};
    descriptor_command_pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    assert(create_pool(device, &descriptor_command_pool_info, nullptr,
        &descriptor_command_pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo descriptor_command_allocate{};
    descriptor_command_allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    descriptor_command_allocate.commandPool = descriptor_command_pool;
    descriptor_command_allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    descriptor_command_allocate.commandBufferCount = 1;
    VkCommandBuffer descriptor_command{};
    assert(allocate_commands(device, &descriptor_command_allocate, &descriptor_command) ==
        VK_SUCCESS);
    VkCommandBufferBeginInfo descriptor_begin{};
    descriptor_begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    // Independent pools allow lookup while other threads register distinct buffers.
    constexpr int registry_workers = 4;
    VkBuffer registry_buffers[registry_workers]{};
    VkCommandPool registry_pools[registry_workers]{};
    VkCommandBuffer registry_commands[registry_workers]{};
    VkDeviceAddress registry_addresses[registry_workers]{};
    for (int i = 0; i < registry_workers; ++i) {
        assert(create_buffer(device, &descriptor_buffer_info, nullptr, &registry_buffers[i]) == VK_SUCCESS);
        assert(bind_buffer(device, registry_buffers[i], descriptor_memory, 0) == VK_SUCCESS);
        assert(create_pool(device, &descriptor_command_pool_info, nullptr, &registry_pools[i]) == VK_SUCCESS);
        auto info = descriptor_command_allocate;
        info.commandPool = registry_pools[i];
        assert(allocate_commands(device, &info, &registry_commands[i]) == VK_SUCCESS);
        assert(begin(registry_commands[i], &descriptor_begin) == VK_SUCCESS);
    }
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::thread registry_threads[registry_workers];
    for (int i = 0; i < registry_workers; ++i) {
        registry_threads[i] = std::thread([&, i] {
            ++ready;
            while (!start.load()) std::this_thread::yield();
            registry_addresses[i] = osvgpu_vulkan_fixture_register_descriptor_buffer_address(device, registry_buffers[i]);
            osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(registry_commands[i], 1, &descriptor_binding_info);
            osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(registry_commands[i],
                VK_PIPELINE_BIND_POINT_COMPUTE, descriptor_pipeline, 0, 1, &descriptor_index, &descriptor_offset);
        });
    }
    while (ready.load() != registry_workers) std::this_thread::yield();
    start.store(true);
    for (auto &thread : registry_threads) thread.join();
    for (int i = 0; i < registry_workers; ++i) {
        assert(registry_addresses[i] && registry_addresses[i] != descriptor_address);
        for (int j = 0; j < i; ++j) assert(registry_addresses[i] != registry_addresses[j]);
        assert(end(registry_commands[i]) == VK_SUCCESS);
        destroy_pool(device, registry_pools[i], nullptr);
        destroy_buffer(device, registry_buffers[i], nullptr);
    }
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1,
        &descriptor_binding_info);
    osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(descriptor_command,
        VK_PIPELINE_BIND_POINT_COMPUTE, descriptor_pipeline, 0, 1, &descriptor_index,
        &descriptor_offset);
    assert(end(descriptor_command) == VK_SUCCESS);
    for (int failure = 0; failure < 2; ++failure) {
        assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
        assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
        osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1, &descriptor_binding_info);
        osvgpu_vulkan_fixture_fail_descriptor_allocation_after(failure);
        osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1, &descriptor_binding_info);
        osvgpu_vulkan_fixture_fail_descriptor_allocation_after(-1);
        assert(osvgpu_vulkan_fixture_descriptor_buffer_recording_state(descriptor_command,
            1, 0, true, VK_NULL_HANDLE, VK_PIPELINE_BIND_POINT_COMPUTE, 0, 0, nullptr, nullptr));
        assert(end(descriptor_command) == VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    for (int failure = 0; failure < 3; ++failure) {
        assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
        assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
        osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1, &descriptor_binding_info);
        osvgpu_vulkan_fixture_fail_descriptor_allocation_after(failure);
        osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(descriptor_command,
            VK_PIPELINE_BIND_POINT_COMPUTE, descriptor_pipeline, 0, 1, &descriptor_index, &descriptor_offset);
        osvgpu_vulkan_fixture_fail_descriptor_allocation_after(-1);
        assert(osvgpu_vulkan_fixture_descriptor_buffer_recording_state(descriptor_command,
            1, 0, true, VK_NULL_HANDLE, VK_PIPELINE_BIND_POINT_COMPUTE, 0, 0, nullptr, nullptr));
        assert(end(descriptor_command) == VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    const VkDeviceSize bad_alignment = 1;
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1,
        &descriptor_binding_info);
    osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(descriptor_command,
        VK_PIPELINE_BIND_POINT_COMPUTE, descriptor_pipeline, 0, 1, &descriptor_index,
        &bad_alignment);
    assert(end(descriptor_command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    const VkDeviceSize bad_range = UINT64_MAX - 255;
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1,
        &descriptor_binding_info);
    osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(descriptor_command,
        VK_PIPELINE_BIND_POINT_COMPUTE, descriptor_pipeline, 0, 1, &descriptor_index,
        &bad_range);
    assert(end(descriptor_command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    const VkDeviceAddress stale_address = descriptor_address + 0x100000;
    auto stale_binding_info = descriptor_binding_info;
    stale_binding_info.address = stale_address;
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1,
        &stale_binding_info);
    assert(end(descriptor_command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1,
        &descriptor_binding_info);
    osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(descriptor_command,
        VK_PIPELINE_BIND_POINT_GRAPHICS, descriptor_pipeline, 0, 1, &descriptor_index,
        &descriptor_offset);
    assert(end(descriptor_command) == VK_SUCCESS);
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1,
        &descriptor_binding_info);
    osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(descriptor_command,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        reinterpret_cast<VkPipelineLayout>(static_cast<uintptr_t>(1)), 0, 1,
        &descriptor_index, &descriptor_offset);
    assert(osvgpu_vulkan_fixture_descriptor_buffer_recording_state(descriptor_command,
        1, 0, true, VK_NULL_HANDLE, VK_PIPELINE_BIND_POINT_COMPUTE, 0, 0,
        nullptr, nullptr));
    assert(end(descriptor_command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    // The buffer stays live so the failure below specifically checks layout lifetime.
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1,
        &descriptor_binding_info);
    osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(descriptor_command,
        VK_PIPELINE_BIND_POINT_COMPUTE, descriptor_pipeline, 0, 1, &descriptor_index,
        &descriptor_offset);
    assert(osvgpu_vulkan_fixture_descriptor_buffer_recording_state(descriptor_command,
        1, 1, false, descriptor_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE, 0, 1,
        &descriptor_index, &descriptor_offset));
    destroy_pipeline_layout(device, descriptor_pipeline, nullptr);
    // Recreate an equivalent layout before ending to cover possible handle reuse.
    VkDescriptorSetLayout replacement_set_layout{};
    assert(create_set_layout(device, &descriptor_layout_info, nullptr, &replacement_set_layout) == VK_SUCCESS);
    auto replacement_pipeline_info = descriptor_pipeline_info;
    replacement_pipeline_info.pSetLayouts = &replacement_set_layout;
    VkPipelineLayout replacement_pipeline{};
    assert(create_pipeline_layout(device, &replacement_pipeline_info, nullptr, &replacement_pipeline) == VK_SUCCESS);
    assert(end(descriptor_command) == VK_ERROR_INITIALIZATION_FAILED);
    destroy_pipeline_layout(device, replacement_pipeline, nullptr);
    destroy_set_layout(device, replacement_set_layout, nullptr);
    assert(osvgpu_vulkan_fixture_register_descriptor_buffer_address(device,
        reinterpret_cast<VkBuffer>(static_cast<uintptr_t>(1))) == 0);
    destroy_buffer(device, descriptor_buffer, nullptr);
    assert(osvgpu_vulkan_fixture_register_descriptor_buffer_address(device, descriptor_buffer) == 0);
    VkBuffer replacement_buffer{};
    assert(create_buffer(device, &descriptor_buffer_info, nullptr, &replacement_buffer) == VK_SUCCESS);
    assert(bind_buffer(device, replacement_buffer, descriptor_memory, 0) == VK_SUCCESS);
    const auto replacement_address = osvgpu_vulkan_fixture_register_descriptor_buffer_address(device, replacement_buffer);
    assert(replacement_address && replacement_address != descriptor_address);
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    assert(begin(descriptor_command, &descriptor_begin) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(descriptor_command, 1, &descriptor_binding_info);
    assert(end(descriptor_command) == VK_ERROR_INITIALIZATION_FAILED);
    destroy_buffer(device, replacement_buffer, nullptr);
    assert(reset_descriptor_command_pool(device, descriptor_command_pool, 0) == VK_SUCCESS);
    destroy_pool(device, descriptor_command_pool, nullptr);
    free_memory(device, descriptor_memory, nullptr);
    assert(!gipa(instance, "vkCmdBindDescriptorBuffersEXT") &&
        !gipa(instance, "vkCmdSetDescriptorBufferOffsetsEXT") &&
        !gdpa(device, "vkCmdBindDescriptorBuffersEXT") &&
        !gdpa(device, "vkCmdSetDescriptorBufferOffsetsEXT"));
    std::puts("PASS private descriptor-buffer bind recorder: registered live address, layout bounds, offset alignment/overflow, stale handles, both bind points, reset and public gates");
    partial_buffer_create = true;
    assert(bind_image(device, source_image, source_image_memory, source_image_req.alignment) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY);
    partial_buffer_create = false;
    assert(bind_image(device, source_image, source_image_memory, 1) ==
        VK_ERROR_MEMORY_MAP_FAILED);
    assert(bind_image(device, source_image, undersized_image_memory, 0) ==
        VK_ERROR_OUT_OF_DEVICE_MEMORY);
    VkBindImageMemoryInfo invalid_image_bind{};
    invalid_image_bind.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
    invalid_image_bind.pNext = &image_req_info;
    invalid_image_bind.image = source_image;
    invalid_image_bind.memory = source_image_memory;
    assert(bind_image2(device, 1, &invalid_image_bind) == VK_ERROR_FEATURE_NOT_PRESENT);
    VkBindImageMemoryInfo image_binds[3]{};
    for (auto &bind_info : image_binds) bind_info.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
    image_binds[0].image = source_image; image_binds[0].memory = source_image_memory;
    image_binds[0].memoryOffset = source_image_req.alignment;
    image_binds[1].image = destination_image; image_binds[1].memory = destination_image_memory;
    image_binds[2].image = one_d_image; image_binds[2].memory = one_d_memory;
    assert(bind_image2(device, 3, image_binds) == VK_SUCCESS);

    // Create a host-transfer-enabled image only in the private WDDM fixture.
    VkImageCreateInfo host_image_info = image_info;
    host_image_info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    host_image_info.usage |= VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
    VkImage host_image{};
    assert(create_image(device, &host_image_info, nullptr, &host_image) == VK_SUCCESS && host_image);
    VkMemoryRequirements host_image_req{};
    get_image_req(device, host_image, &host_image_req);
    VkDeviceMemory host_image_memory = alloc(host_image_req.size);
    assert(bind_image(device, host_image, host_image_memory, 0) == VK_SUCCESS);

    // Both aliases share the transactional host transition implementation.
    // Undefined may discard prior contents; subsequent oldLayout values must
    // exactly match the tracked layout for the selected range.
    VkHostImageLayoutTransitionInfo host_transition{};
    host_transition.sType = VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO;
    host_transition.image = host_image;
    host_transition.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    host_transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    host_transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkResult host_initial_result = transition_core(device, 1, &host_transition);
    if (host_initial_result != VK_SUCCESS)
        std::printf("host image initial transition result=%d\n", static_cast<int>(host_initial_result));
    assert(host_initial_result == VK_SUCCESS);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    host_transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    assert(transition_ext(device, 1, reinterpret_cast<const VkHostImageLayoutTransitionInfoEXT *>(
        &host_transition)) == VK_SUCCESS);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED; // no longer current
    host_transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    assert(transition_core(device, 1, &host_transition) == VK_ERROR_INITIALIZATION_FAILED);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL; // stale old layout
    host_transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    assert(transition_core(device, 1, &host_transition) == VK_ERROR_INITIALIZATION_FAILED);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    host_transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkHostImageLayoutTransitionInfo invalid_host_transition = host_transition;
    invalid_host_transition.subresourceRange.baseMipLevel = 1;
    VkHostImageLayoutTransitionInfo batch[2] = {host_transition, invalid_host_transition};
    assert(transition_ext(device, 2, batch) == VK_ERROR_INITIALIZATION_FAILED);
    // Reapplying the original oldLayout proves the failed batch did not commit.
    assert(transition_core(device, 1, &host_transition) == VK_SUCCESS);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    host_transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    assert(transition_ext(device, 1, &host_transition) == VK_SUCCESS);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    host_transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    host_transition.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
    host_transition.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    assert(transition_core(device, 1, &host_transition) == VK_SUCCESS);
    // Copy aliases share the linear R8 implementation. Padded host rows,
    // nonuniform bytes and guards exercise both directions and batch rollback.
    std::vector<uint8_t> host_upload(4 + 4 * 10 + 8, 0xc7);
    std::vector<uint8_t> host_download(4 + 4 * 12 + 8, 0x5a);
    VkMemoryToImageCopy host_upload_region{};
    host_upload_region.sType = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY;
    host_upload_region.pHostPointer = host_upload.data() + 4;
    host_upload_region.memoryRowLength = 10;
    host_upload_region.memoryImageHeight = 6;
    host_upload_region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    host_upload_region.imageExtent = {8, 4, 1};
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 8; ++x)
            host_upload[4 + y * 10 + x] = static_cast<uint8_t>(11 + y * 23 + x * 3);
    assert(osvgpu_vulkan_fixture_copy_memory_to_image(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 1, &host_upload_region) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_copy_memory_to_image(device, host_image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1, &host_upload_region) ==
        VK_ERROR_INITIALIZATION_FAILED);

    // Exercise the typed Vulkan 1.4 / EXT ingress, including its info-level
    // flags and all-region preflight, while keeping production dispatch gated.
    VkCopyMemoryToImageInfo typed_upload{};
    typed_upload.sType = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO;
    typed_upload.dstImage = host_image;
    typed_upload.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    typed_upload.regionCount = 1;
    typed_upload.pRegions = &host_upload_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &typed_upload) == VK_SUCCESS);
    std::vector<uint8_t> typed_memcpy_bytes(32);
    for (uint32_t i = 0; i < typed_memcpy_bytes.size(); ++i)
        typed_memcpy_bytes[i] = static_cast<uint8_t>(0x31 + i);
    VkMemoryToImageCopy typed_memcpy_region = host_upload_region;
    typed_memcpy_region.pHostPointer = typed_memcpy_bytes.data();
    typed_memcpy_region.memoryRowLength = 0;
    typed_memcpy_region.memoryImageHeight = 0;
    typed_upload.flags = VK_HOST_IMAGE_COPY_MEMCPY_BIT;
    typed_upload.pRegions = &typed_memcpy_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info_ext(device,
        reinterpret_cast<const VkCopyMemoryToImageInfoEXT *>(&typed_upload)) == VK_SUCCESS);
    std::vector<uint8_t> tight_output(32, 0x5a);
    VkImageToMemoryCopy tight_region{};
    tight_region.imageSubresource = typed_memcpy_region.imageSubresource;
    tight_region.imageExtent = typed_memcpy_region.imageExtent;
    tight_region.sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY;
    tight_region.pHostPointer = tight_output.data();
    VkCopyImageToMemoryInfo tight_info{};
    tight_info.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO;
    tight_info.srcImage = host_image;
    tight_info.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    tight_info.regionCount = 1;
    tight_info.pRegions = &tight_region;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device,
        &tight_info) == VK_SUCCESS);
    assert(tight_output == typed_memcpy_bytes);
    std::vector<uint8_t> typed_memcpy_output(32, 0x5a);
    VkImageToMemoryCopy typed_memcpy_read{};
    typed_memcpy_read.sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY;
    typed_memcpy_read.pHostPointer = typed_memcpy_output.data();
    typed_memcpy_read.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    typed_memcpy_read.imageExtent = {8, 4, 1};
    VkCopyImageToMemoryInfo typed_download{};
    typed_download.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO;
    typed_download.flags = VK_HOST_IMAGE_COPY_MEMCPY_BIT;
    typed_download.srcImage = host_image;
    typed_download.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    typed_download.regionCount = 1;
    typed_download.pRegions = &typed_memcpy_read;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device,
        &typed_download) == VK_SUCCESS);
    assert(typed_memcpy_output == typed_memcpy_bytes);
    VkImageToMemoryCopy padded_typed_region = typed_memcpy_read;
    padded_typed_region.pHostPointer = host_download.data() + 4;
    padded_typed_region.memoryRowLength = 12;
    padded_typed_region.memoryImageHeight = 5;
    VkCopyImageToMemoryInfo padded_typed_download = typed_download;
    padded_typed_download.flags = 0;
    padded_typed_download.pRegions = &padded_typed_region;
    std::fill(host_download.begin(), host_download.end(), 0x5a);
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info_ext(device,
        reinterpret_cast<const VkCopyImageToMemoryInfoEXT *>(
            &padded_typed_download)) == VK_SUCCESS);
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 8; ++x)
            assert(host_download[4 + y * 12 + x] == typed_memcpy_bytes[y * 8 + x]);
        for (uint32_t x = 8; x < 12; ++x)
            assert(host_download[4 + y * 12 + x] == 0x5a);
    }
    // Interleave two disjoint row spans inside overlapping padded envelopes.
    constexpr uint32_t interleaved_pitch = 20;
    constexpr uint32_t interleaved_start = 4;
    constexpr uint32_t interleaved_width = 8;
    std::vector<uint8_t> padded_disjoint_output(120, 0x5a);
    VkImageToMemoryCopy padded_disjoint_regions[2] = {
        padded_typed_region, padded_typed_region};
    for (uint32_t region = 0; region < 2; ++region) {
        padded_disjoint_regions[region].memoryRowLength = interleaved_pitch;
        padded_disjoint_regions[region].pHostPointer = padded_disjoint_output.data() +
            interleaved_start + region * interleaved_width;
    }
    padded_typed_download.regionCount = 2;
    padded_typed_download.pRegions = padded_disjoint_regions;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device,
        &padded_typed_download) == VK_SUCCESS);
    auto interleaved_expected = std::vector<uint8_t>(padded_disjoint_output.size(), 0x5a);
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t region = 0; region < 2; ++region)
            std::memcpy(interleaved_expected.data() + interleaved_start +
                    y * interleaved_pitch + region * interleaved_width,
                typed_memcpy_bytes.data() + y * interleaved_width, interleaved_width);
    assert(padded_disjoint_output == interleaved_expected);

    VkCopyMemoryToImageInfo invalid_typed_upload = typed_upload;
    invalid_typed_upload.flags = 0x80000000u;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &invalid_typed_upload) == VK_ERROR_INITIALIZATION_FAILED);
    invalid_typed_upload = typed_upload;
    invalid_typed_upload.pNext = &host_upload_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &invalid_typed_upload) == VK_ERROR_INITIALIZATION_FAILED);
    invalid_typed_upload = typed_upload;
    invalid_typed_upload.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info_ext(device,
        reinterpret_cast<const VkCopyMemoryToImageInfoEXT *>(&invalid_typed_upload)) ==
        VK_ERROR_INITIALIZATION_FAILED);
    VkMemoryToImageCopy invalid_memcpy_region = typed_memcpy_region;
    invalid_memcpy_region.pNext = &host_upload_region;
    invalid_typed_upload = typed_upload;
    invalid_typed_upload.flags = 0;
    invalid_typed_upload.pRegions = &invalid_memcpy_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &invalid_typed_upload) == VK_ERROR_INITIALIZATION_FAILED);
    invalid_memcpy_region = typed_memcpy_region;
    invalid_memcpy_region.imageOffset.x = 1;
    invalid_typed_upload = typed_upload;
    invalid_typed_upload.pRegions = &invalid_memcpy_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &invalid_typed_upload) == VK_ERROR_INITIALIZATION_FAILED);
    invalid_memcpy_region = typed_memcpy_region;
    invalid_memcpy_region.memoryRowLength = 8;
    invalid_typed_upload = typed_upload;
    invalid_typed_upload.pRegions = &invalid_memcpy_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &invalid_typed_upload) == VK_ERROR_INITIALIZATION_FAILED);
    invalid_memcpy_region = typed_memcpy_region;
    invalid_memcpy_region.memoryRowLength = static_cast<uint32_t>(INT32_MAX) + 1u;
    invalid_typed_upload = typed_upload;
    invalid_typed_upload.flags = 0;
    invalid_typed_upload.pRegions = &invalid_memcpy_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &invalid_typed_upload) == VK_ERROR_INITIALIZATION_FAILED);
    invalid_memcpy_region = typed_memcpy_region;
    invalid_memcpy_region.imageExtent.width = 7;
    invalid_typed_upload = typed_upload;
    invalid_typed_upload.pRegions = &invalid_memcpy_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &invalid_typed_upload) == VK_ERROR_INITIALIZATION_FAILED);

    VkMemoryToImageCopy overlapping_upload[2] = {typed_memcpy_region,
        typed_memcpy_region};
    std::fill(typed_memcpy_bytes.begin(), typed_memcpy_bytes.end(), 0x71);
    typed_upload.flags = 0;
    typed_upload.regionCount = 2;
    typed_upload.pRegions = overlapping_upload;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &typed_upload) == VK_ERROR_INITIALIZATION_FAILED);
    typed_download.flags = VK_HOST_IMAGE_COPY_MEMCPY_BIT;
    typed_download.regionCount = 1;
    typed_download.pRegions = &typed_memcpy_read;
    std::fill(typed_memcpy_output.begin(), typed_memcpy_output.end(), 0x5a);
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info_ext(device,
        reinterpret_cast<const VkCopyImageToMemoryInfoEXT *>(&typed_download)) == VK_SUCCESS);
    for (uint32_t i = 0; i < typed_memcpy_bytes.size(); ++i)
        assert(typed_memcpy_output[i] == static_cast<uint8_t>(0x31 + i));
    VkImageToMemoryCopy overlapping_download[2] = {typed_memcpy_read,
        typed_memcpy_read};
    std::vector<uint8_t> overlap_guard(64, 0xa9);
    overlapping_download[0].pHostPointer = overlap_guard.data() + 4;
    overlapping_download[1].pHostPointer = overlap_guard.data() + 4;
    typed_download.flags = 0;
    typed_download.regionCount = 2;
    typed_download.pRegions = overlapping_download;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device,
        &typed_download) == VK_ERROR_INITIALIZATION_FAILED);
    for (uint8_t byte : overlap_guard) assert(byte == 0xa9);
    VkCopyImageToMemoryInfo invalid_typed_download = typed_download;
    invalid_typed_download.pNext = &typed_memcpy_read;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device,
        &invalid_typed_download) == VK_ERROR_INITIALIZATION_FAILED);
    VkImageToMemoryCopy chained_download_region = typed_memcpy_read;
    chained_download_region.pNext = &typed_memcpy_region;
    std::fill(typed_memcpy_output.begin(), typed_memcpy_output.end(), 0xa9);
    invalid_typed_download = typed_download;
    invalid_typed_download.flags = 0;
    invalid_typed_download.regionCount = 1;
    invalid_typed_download.pRegions = &chained_download_region;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info_ext(device,
        reinterpret_cast<const VkCopyImageToMemoryInfoEXT *>(
            &invalid_typed_download)) == VK_ERROR_INITIALIZATION_FAILED);
    for (uint8_t byte : typed_memcpy_output) assert(byte == 0xa9);
    typed_upload.regionCount = 1;
    typed_upload.pRegions = &host_upload_region;
    typed_upload.flags = 0;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
        &typed_upload) == VK_SUCCESS);
    std::puts("PASS private typed host memory-copy ingress: core/EXT info, structure/region chains, flags, zero strides, full-subresource memcpy, batch atomicity and row-byte overlap; public dispatch gated");
    VkImageToMemoryCopy host_download_region{};
    host_download_region.sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY;
    host_download_region.pHostPointer = host_download.data() + 4;
    host_download_region.memoryRowLength = 12;
    host_download_region.memoryImageHeight = 5;
    host_download_region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    host_download_region.imageExtent = {8, 4, 1};
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_ext(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 1, reinterpret_cast<const VkImageToMemoryCopyEXT *>(
            &host_download_region)) == VK_SUCCESS);
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 8; ++x)
            assert(host_download[4 + y * 12 + x] == static_cast<uint8_t>(11 + y * 23 + x * 3));
        for (uint32_t x = 8; x < 12; ++x) assert(host_download[4 + y * 12 + x] == 0x5a);
    }
    for (uint32_t i = 0; i < 4; ++i) assert(host_download[i] == 0x5a);
    for (uint32_t i = 4 + 4 * 12; i < host_download.size(); ++i) assert(host_download[i] == 0x5a);
    VkMemoryToImageCopy bad_host_upload = host_upload_region;
    bad_host_upload.memoryRowLength = 7;
    VkMemoryToImageCopy host_upload_batch[2] = {host_upload_region, bad_host_upload};
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_ext(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 2, reinterpret_cast<const VkMemoryToImageCopyEXT *>(
            host_upload_batch)) == VK_ERROR_INITIALIZATION_FAILED);
    VkImageToMemoryCopy bad_host_download = host_download_region;
    bad_host_download.imageExtent.width = 9;
    std::array<uint8_t, 8> rejected_output{};
    rejected_output.fill(0xa9);
    bad_host_download.pHostPointer = rejected_output.data();
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 1, &bad_host_download) == VK_ERROR_INITIALIZATION_FAILED);
    for (uint8_t byte : rejected_output) assert(byte == 0xa9);
    // An invalid Z in the second region must reject the entire batch before
    // the first region can change image data or write to a host destination.
    auto alternate_upload = host_upload;
    std::fill(alternate_upload.begin(), alternate_upload.end(), 0x3c);
    host_upload_batch[0].pHostPointer = alternate_upload.data() + 4;
    host_upload_batch[1] = host_upload_batch[0];
    host_upload_batch[1].imageOffset.z = 1;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 2, host_upload_batch) == VK_ERROR_INITIALIZATION_FAILED);
    auto guarded_download = host_download;
    std::fill(guarded_download.begin(), guarded_download.end(), 0xa9);
    VkImageToMemoryCopy host_download_batch[2] = {host_download_region, host_download_region};
    for (auto &region : host_download_batch)
        region.pHostPointer = guarded_download.data() + 4;
    host_download_batch[1].imageOffset.z = -1;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 2, host_download_batch) == VK_ERROR_INITIALIZATION_FAILED);
    for (uint8_t byte : guarded_download) assert(byte == 0xa9);
    std::fill(guarded_download.begin(), guarded_download.end(), 0x5a);
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 1, host_download_batch) == VK_SUCCESS);
    assert(guarded_download == host_download);
    VkImage host_dst{};
    assert(create_image(device, &host_image_info, nullptr, &host_dst) == VK_SUCCESS && host_dst);
    VkMemoryRequirements host_dst_req{};
    get_image_req(device, host_dst, &host_dst_req);
    VkDeviceMemory host_dst_memory = alloc(host_dst_req.size);
    assert(bind_image(device, host_dst, host_dst_memory, 0) == VK_SUCCESS);
    VkHostImageLayoutTransitionInfo dst_transition = host_transition;
    dst_transition.image = host_dst;
    dst_transition.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    dst_transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    assert(transition_ext(device, 1, &dst_transition) == VK_SUCCESS);
    std::vector<uint8_t> dst_initial(32, 0x6d);
    VkMemoryToImageCopy dst_upload = host_upload_region;
    dst_upload.pHostPointer = dst_initial.data();
    dst_upload.memoryRowLength = 8;
    dst_upload.memoryImageHeight = 4;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image(device, host_dst,
        VK_IMAGE_LAYOUT_GENERAL, 1, &dst_upload) == VK_SUCCESS);
    VkImageCopy2 image_region{};
    image_region.sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2;
    image_region.srcSubresource = image_region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    image_region.srcOffset = {2, 1, 0};
    image_region.dstOffset = {1, 0, 0};
    image_region.extent = {4, 2, 1};
    VkCopyImageToImageInfo image_copy{};
    image_copy.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO;
    image_copy.srcImage = host_image;
    image_copy.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    image_copy.dstImage = host_dst;
    image_copy.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    image_copy.regionCount = 1;
    image_copy.pRegions = &image_region;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_SUCCESS);
    VkImageCreateInfo different_initial_info = host_image_info;
    different_initial_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage host_different_initial{};
    assert(create_image(device, &different_initial_info, nullptr, &host_different_initial) == VK_SUCCESS);
    VkMemoryRequirements different_initial_req{};
    get_image_req(device, host_different_initial, &different_initial_req);
    VkDeviceMemory different_initial_memory = alloc(different_initial_req.size);
    assert(bind_image(device, host_different_initial, different_initial_memory, 0) == VK_SUCCESS);
    VkHostImageLayoutTransitionInfo different_initial_transition = dst_transition;
    different_initial_transition.image = host_different_initial;
    different_initial_transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    assert(transition_core(device, 1, &different_initial_transition) == VK_SUCCESS);
    image_copy.dstImage = host_different_initial;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_ERROR_INITIALIZATION_FAILED);
    image_copy.dstImage = host_dst;
    auto dst_read = host_download_region;
    dst_read.pHostPointer = host_download.data() + 4;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_ext(device, host_dst,
        VK_IMAGE_LAYOUT_GENERAL, 1, reinterpret_cast<const VkImageToMemoryCopyEXT *>(&dst_read)) == VK_SUCCESS);
    for (uint32_t y = 0; y < 4; ++y) for (uint32_t x = 0; x < 8; ++x) {
        const uint8_t expected = (x >= 1 && x < 5 && y < 2)
            ? static_cast<uint8_t>(11 + (y + 1) * 23 + (x + 1) * 3) : 0x6d;
        assert(host_download[4 + y * 12 + x] == expected);
    }
    image_region.srcOffset = image_region.dstOffset = {0, 0, 0};
    image_region.extent = {8, 4, 1};
    assert(osvgpu_vulkan_fixture_copy_image_to_image_ext(device,
        reinterpret_cast<const VkCopyImageToImageInfoEXT *>(&image_copy)) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_dst,
        VK_IMAGE_LAYOUT_GENERAL, 1, &dst_read) == VK_SUCCESS);
    for (uint32_t y = 0; y < 4; ++y) for (uint32_t x = 0; x < 8; ++x)
        assert(host_download[4 + y * 12 + x] == static_cast<uint8_t>(11 + y * 23 + x * 3));
    image_region.srcOffset = {2, 1, 0};
    image_region.dstOffset = {1, 0, 0};
    image_region.extent = {4, 2, 1};
    assert(osvgpu_vulkan_fixture_copy_image_to_image_ext(device,
        reinterpret_cast<const VkCopyImageToImageInfoEXT *>(&image_copy)) == VK_SUCCESS);
    std::vector<uint8_t> before_invalid(32);
    VkImageToMemoryCopy before_region = dst_read;
    before_region.pHostPointer = before_invalid.data();
    before_region.memoryRowLength = 8;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_dst,
        VK_IMAGE_LAYOUT_GENERAL, 1, &before_region) == VK_SUCCESS);
    const auto before_invalid_snapshot = before_invalid;
    VkImageCopy2 host_copy_invalid_regions[2] = {image_region, image_region};
    host_copy_invalid_regions[0].dstOffset = {0, 2, 0};
    host_copy_invalid_regions[1].srcOffset.z = 1;
    image_copy.regionCount = 2;
    image_copy.pRegions = host_copy_invalid_regions;
    assert(osvgpu_vulkan_fixture_copy_image_to_image_ext(device,
        reinterpret_cast<const VkCopyImageToImageInfoEXT *>(&image_copy)) == VK_ERROR_INITIALIZATION_FAILED);
    host_copy_invalid_regions[1].srcOffset.z = 0;
    host_copy_invalid_regions[1].dstOffset = {7, 3, 0};
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_ERROR_INITIALIZATION_FAILED);
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_dst,
        VK_IMAGE_LAYOUT_GENERAL, 1, &before_region) == VK_SUCCESS);
    assert(before_invalid == before_invalid_snapshot);
    VkImageCopy2 destination_overlap[2] = {image_region, image_region};
    destination_overlap[0].dstOffset = {0, 2, 0};
    destination_overlap[1].dstOffset = {2, 2, 0};
    image_copy.pRegions = destination_overlap;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_ERROR_INITIALIZATION_FAILED);
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_dst,
        VK_IMAGE_LAYOUT_GENERAL, 1, &before_region) == VK_SUCCESS);
    assert(before_invalid == before_invalid_snapshot);
    assert(osvgpu_vulkan_fixture_copy_image_to_image_ext(device,
        reinterpret_cast<const VkCopyImageToImageInfoEXT *>(&image_copy)) == VK_ERROR_INITIALIZATION_FAILED);
    assert(osvgpu_vulkan_fixture_copy_image_to_memory(device, host_dst,
        VK_IMAGE_LAYOUT_GENERAL, 1, &before_region) == VK_SUCCESS);
    assert(before_invalid == before_invalid_snapshot);
    VkImageCopy2 cross_overlap[2] = {image_region, image_region};
    cross_overlap[0].srcOffset = {0, 0, 0}; cross_overlap[0].dstOffset = {4, 0, 0};
    cross_overlap[0].extent = {2, 1, 1};
    cross_overlap[1].srcOffset = {4, 0, 0}; cross_overlap[1].dstOffset = {6, 0, 0};
    cross_overlap[1].extent = {2, 1, 1};
    image_copy.srcImage = image_copy.dstImage = host_image;
    image_copy.regionCount = 2; image_copy.pRegions = cross_overlap;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_ERROR_INITIALIZATION_FAILED);
    image_copy.srcImage = host_image; image_copy.dstImage = host_dst;
    image_copy.regionCount = 1; image_copy.pRegions = &image_region;
    image_copy.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_ERROR_INITIALIZATION_FAILED);
    image_copy.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    osvgpu_vulkan_fixture_set_queue_busy_for_test(device, VK_TRUE);
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_ERROR_INITIALIZATION_FAILED);
    osvgpu_vulkan_fixture_set_queue_busy_for_test(device, VK_FALSE);
    VkMemoryToImageCopy null_host_pointer = host_upload_region;
    null_host_pointer.pHostPointer = nullptr;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_ext(device, host_image,
        VK_IMAGE_LAYOUT_GENERAL, 1, reinterpret_cast<const VkMemoryToImageCopyEXT *>(
            &null_host_pointer)) == VK_ERROR_INITIALIZATION_FAILED);
    assert(!gipa(instance, "vkCopyMemoryToImage") && gipa(instance, "vkCopyMemoryToImageEXT") &&
        !gipa(instance, "vkCopyImageToMemory") && gipa(instance, "vkCopyImageToMemoryEXT") &&
        !gipa(instance, "vkCopyImageToImage") && gipa(instance, "vkCopyImageToImageEXT") &&
        !gdpa(device, "vkCopyMemoryToImage") && !gdpa(device, "vkCopyMemoryToImageEXT") &&
        !gdpa(device, "vkCopyImageToMemory") && !gdpa(device, "vkCopyImageToMemoryEXT") &&
        !gdpa(device, "vkCopyImageToImage") && !gdpa(device, "vkCopyImageToImageEXT"));
    host_transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkHostImageLayoutTransitionInfo bad_s_type = host_transition;
    bad_s_type.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    assert(transition_core(device, 1, &bad_s_type) == VK_ERROR_INITIALIZATION_FAILED);
    VkHostImageLayoutTransitionInfo no_host_usage = host_transition;
    no_host_usage.image = source_image;
    assert(transition_core(device, 1, &no_host_usage) == VK_ERROR_INITIALIZATION_FAILED);
    VkDevice foreign_device{};
    assert(create_device_api(physical, &device_info, nullptr, &foreign_device) == VK_SUCCESS && foreign_device);
    const auto foreign_create_image = reinterpret_cast<PFN_vkCreateImage>(gdpa(foreign_device, "vkCreateImage"));
    const auto foreign_destroy_image = reinterpret_cast<PFN_vkDestroyImage>(gdpa(foreign_device, "vkDestroyImage"));
    VkImage foreign_image{};
    assert(foreign_create_image(foreign_device, &host_image_info, nullptr, &foreign_image) == VK_SUCCESS && foreign_image);
    image_copy.srcImage = foreign_image;
    image_copy.dstImage = host_dst;
    image_copy.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    image_copy.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_ERROR_INITIALIZATION_FAILED);
    VkHostImageLayoutTransitionInfo foreign_transition = host_transition;
    foreign_transition.image = foreign_image;
    assert(transition_ext(device, 1, &foreign_transition) == VK_ERROR_INITIALIZATION_FAILED);
    foreign_destroy_image(foreign_device, foreign_image, nullptr);
    destroy_device_api(foreign_device, nullptr);
    // Exercise both advertised transfer layouts through typed and image copies.
    VkHostImageLayoutTransitionInfo src_transfer = dst_transition;
    src_transfer.image = host_image;
    src_transfer.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    src_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkHostImageLayoutTransitionInfo dst_transfer = src_transfer;
    dst_transfer.image = host_dst;
    dst_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    assert(transition_core(device, 1, &src_transfer) == VK_SUCCESS);
    assert(transition_core(device, 1, &dst_transfer) == VK_SUCCESS);
    typed_upload.flags = 0; typed_upload.dstImage = host_dst;
    typed_upload.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    typed_upload.pRegions = &host_upload_region;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device, &typed_upload) == VK_SUCCESS);
    tight_info.srcImage = host_image;
    tight_info.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device, &tight_info) == VK_SUCCESS);
    image_copy.srcImage = host_image; image_copy.dstImage = host_dst;
    image_copy.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    image_copy.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_SUCCESS);
    src_transfer.oldLayout = src_transfer.newLayout; src_transfer.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    dst_transfer.oldLayout = dst_transfer.newLayout; dst_transfer.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    assert(transition_core(device, 1, &src_transfer) == VK_SUCCESS);
    assert(transition_core(device, 1, &dst_transfer) == VK_SUCCESS);
    image_copy.srcImageLayout = image_copy.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkImageCreateInfo host_only_info = host_image_info;
    host_only_info.usage = VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
    VkImage host_only_image{};
    assert(create_image(device, &host_only_info, nullptr, &host_only_image) == VK_SUCCESS);
    VkMemoryRequirements host_only_req{};
    get_image_req(device, host_only_image, &host_only_req);
    VkDeviceMemory host_only_memory = alloc(host_only_req.size);
    assert(bind_image(device, host_only_image, host_only_memory, 0) == VK_SUCCESS);
    VkImage host_only_dst{};
    assert(create_image(device, &host_only_info, nullptr, &host_only_dst) == VK_SUCCESS);
    VkMemoryRequirements host_only_dst_req{};
    get_image_req(device, host_only_dst, &host_only_dst_req);
    VkDeviceMemory host_only_dst_memory = alloc(host_only_dst_req.size);
    assert(bind_image(device, host_only_dst, host_only_dst_memory, 0) == VK_SUCCESS);
    VkHostImageLayoutTransitionInfo host_only_transition = dst_transition;
    host_only_transition.image = host_only_image;
    host_only_transition.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    host_only_transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    assert(transition_core(device, 1, &host_only_transition) == VK_SUCCESS);
    host_only_transition.image = host_only_dst;
    assert(transition_core(device, 1, &host_only_transition) == VK_SUCCESS);
    typed_upload.dstImage = host_only_image; typed_upload.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    assert(osvgpu_vulkan_fixture_copy_memory_to_image_info(device, &typed_upload) == VK_SUCCESS);
    tight_info.srcImage = host_only_image; tight_info.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device, &tight_info) == VK_SUCCESS);
    image_region.srcOffset = image_region.dstOffset = {0, 0, 0};
    image_region.extent = {8, 4, 1};
    image_copy.srcImage = host_only_image; image_copy.dstImage = host_only_dst;
    assert(osvgpu_vulkan_fixture_copy_image_to_image(device, &image_copy) == VK_SUCCESS);
    tight_info.srcImage = host_only_dst;
    assert(osvgpu_vulkan_fixture_copy_image_to_memory_info(device, &tight_info) == VK_SUCCESS);
    for (uint32_t y = 0; y < 4; ++y) for (uint32_t x = 0; x < 8; ++x)
        assert(tight_output[y * 8 + x] == host_upload[4 + y * 10 + x]);
    destroy_image(device, host_only_dst, nullptr);
    image_copy.srcImage = host_only_image;
    image_copy.dstImage = host_dst;
    assert(osvgpu_vulkan_fixture_copy_image_to_image_ext(device,
        reinterpret_cast<const VkCopyImageToImageInfoEXT *>(&image_copy)) == VK_ERROR_INITIALIZATION_FAILED);
    VkHostImageLayoutTransitionInfo bad_src_layout = host_transition;
    bad_src_layout.image = host_only_image;
    bad_src_layout.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    bad_src_layout.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    assert(transition_core(device, 1, &bad_src_layout) == VK_ERROR_INITIALIZATION_FAILED);
    VkHostImageLayoutTransitionInfo bad_dst_layout = bad_src_layout;
    bad_dst_layout.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    assert(transition_ext(device, 1, &bad_dst_layout) == VK_ERROR_INITIALIZATION_FAILED);
    VkHostImageLayoutTransitionInfo rollback_batch[2] = {host_transition, bad_src_layout};
    rollback_batch[0].image = host_image;
    rollback_batch[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    rollback_batch[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    assert(transition_core(device, 2, rollback_batch) == VK_ERROR_INITIALIZATION_FAILED);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    host_transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    assert(transition_core(device, 1, &host_transition) == VK_SUCCESS);
    host_transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    host_transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    assert(transition_core(device, 1, &host_transition) == VK_SUCCESS);
    assert(transition_ext(device, 1, &bad_dst_layout) == VK_ERROR_INITIALIZATION_FAILED);
    assert(transition_ext(device, 1, &bad_src_layout) == VK_ERROR_INITIALIZATION_FAILED);
    assert(osvgpu_vulkan_fixture_copy_memory_to_image(device, host_only_image,
        VK_IMAGE_LAYOUT_PREINITIALIZED, 1, &null_host_pointer) == VK_ERROR_INITIALIZATION_FAILED);
    destroy_image(device, host_only_image, nullptr);
    destroy_image(device, host_different_initial, nullptr);
    destroy_image(device, host_dst, nullptr);
    assert(osvgpu_vulkan_fixture_copy_memory_to_image(device, host_only_image,
        VK_IMAGE_LAYOUT_PREINITIALIZED, 1, &host_upload_region) == VK_ERROR_INITIALIZATION_FAILED);
    std::puts("PASS private host image layout transition fixture: core/EXT aliases, exact layouts, remaining subresource range, ownership, whole-batch rollback and deferred-use exclusion; public capability/dispatch gated");
    std::puts("PASS private host image-to-image copy fixture: core/EXT aliases, full/partial regions, layouts/usages, bounds/Z atomicity, shared-backing overlap, queue exclusion and public dispatch gates");
    // This private synthetic chain exercises the linear helper; the profile does
    // not enable host image copy, so it is not a legal public extension query.
    VkSubresourceHostMemcpySize host_size{};
    host_size.sType = VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE;
    host_size.size = ~VkDeviceSize{0};
    untouched_chain.pNext = &host_size;
    subresource2.pNext = nullptr;
    get_layout(device, source_image, &subresource2.imageSubresource, &source_layout);
    osvgpu_vulkan_fixture_get_image_subresource_layout2(device, source_image, &subresource2, &layout2);
    assert(source_image_req.alignment != 0 && source_layout.offset == 0 &&
        layout2.subresourceLayout.offset == source_layout.offset &&
        layout2.subresourceLayout.rowPitch == source_layout.rowPitch &&
        layout2.subresourceLayout.size == source_layout.size &&
        layout2.subresourceLayout.arrayPitch == source_layout.arrayPitch &&
        layout2.subresourceLayout.depthPitch == source_layout.depthPitch &&
        host_size.size == source_layout.size && untouched_chain.value == 0x12345678 &&
        layout2.pNext == &untouched_chain && untouched_chain.pNext == &host_size);
    untouched_chain.pNext = nullptr;

    VkImageViewCreateInfo transfer_view_info = view_info;
    transfer_view_info.image = source_image;
    VkImageView transfer_view{};
    assert(create_image_view(device, &transfer_view_info, nullptr, &transfer_view) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !transfer_view);
    assert(create_image_view(device, &one_d_view_info, &image_allocator,
        &device_teardown_view) == VK_SUCCESS && device_teardown_view);

    void *mapped{};
    assert(map_memory(device, source_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *source_bytes = static_cast<unsigned char *>(mapped);
    std::memset(source_bytes, 0xa7, 4096);
    for (unsigned i = 0; i < 40; ++i)
        source_bytes[i] = static_cast<unsigned char>((i * 7 + 3) & 0xff);
    unmap_memory(device, source_buffer_memory);
    assert(map_memory(device, destination_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memset(mapped, 0xd3, 4096);
    unmap_memory(device, destination_buffer_memory);

    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memset(mapped, 0xcc, 8192);
    unmap_memory(device, source_image_memory);
    assert(map_memory(device, destination_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memset(mapped, 0xcc, 4096);
    unmap_memory(device, destination_image_memory);
    assert(map_memory(device, one_d_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memset(mapped, 0xcc, 4096);
    unmap_memory(device, one_d_memory);

    VkQueue queue{};
    get_queue(device, 0, 0, &queue);
    assert(queue);
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};
    assert(create_pool(device, &pool_info, &image_allocator, &pool) == VK_SUCCESS && pool);
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    VkCommandBuffer command{};
    assert(allocate_commands(device, &command_info, &command) == VK_SUCCESS && command);
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    auto barrier_image = [&](VkCommandBuffer cmd, VkImage image, VkImageLayout old_layout,
        VkImageLayout new_layout, VkAccessFlags source_access, VkAccessFlags destination_access,
        VkPipelineStageFlags source_stage, VkPipelineStageFlags destination_stage) {
        VkImageMemoryBarrier image_barrier{};
        image_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        image_barrier.srcAccessMask = source_access;
        image_barrier.dstAccessMask = destination_access;
        image_barrier.oldLayout = old_layout;
        image_barrier.newLayout = new_layout;
        image_barrier.srcQueueFamilyIndex = image_barrier.dstQueueFamilyIndex =
            VK_QUEUE_FAMILY_IGNORED;
        image_barrier.image = image;
        image_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier(cmd, source_stage, destination_stage, 0, 0, nullptr, 0, nullptr,
            1, &image_barrier);
    };

    // Fail the second image plan inside a secondary after a primary transition.
    const auto execute = reinterpret_cast<PFN_vkCmdExecuteCommands>(gdpa(device, "vkCmdExecuteCommands"));
    const auto create_fence = reinterpret_cast<PFN_vkCreateFence>(gdpa(device, "vkCreateFence"));
    const auto fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(gdpa(device, "vkGetFenceStatus"));
    const auto destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(gdpa(device, "vkDestroyFence"));
    const auto create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(gdpa(device, "vkCreateSemaphore"));
    const auto destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(gdpa(device, "vkDestroySemaphore"));
    assert(execute && create_fence && fence_status && destroy_fence && create_semaphore && destroy_semaphore);
    VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence allocation_fence{};
    assert(create_fence(device, &fi, nullptr, &allocation_fence) == VK_SUCCESS);
    VkSemaphoreCreateInfo si{}; si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkSemaphore allocation_semaphore{};
    assert(create_semaphore(device, &si, nullptr, &allocation_semaphore) == VK_SUCCESS);
    command_info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    VkCommandBuffer secondary{};
    assert(allocate_commands(device, &command_info, &secondary) == VK_SUCCESS);
    VkCommandBufferInheritanceInfo inheritance{};
    inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
    VkCommandBufferBeginInfo secondary_begin = begin_info;
    secondary_begin.pInheritanceInfo = &inheritance;
    assert(begin(secondary, &secondary_begin) == VK_SUCCESS);
    barrier_image(secondary, destination_image, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_GENERAL, 0, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    assert(end(secondary) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_PREINITIALIZED,
        VK_IMAGE_LAYOUT_GENERAL, 0, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    execute(command, 1, &secondary);
    assert(end(command) == VK_SUCCESS);
    VkSubmitInfo allocation_submit{}; allocation_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    allocation_submit.commandBufferCount = 1; allocation_submit.pCommandBuffers = &command;
    allocation_submit.signalSemaphoreCount = 1; allocation_submit.pSignalSemaphores = &allocation_semaphore;
    osvgpu_vulkan_fixture_fail_layout_allocation_after(1);
    assert(submit(queue, 1, &allocation_submit, allocation_fence) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(fence_status(device, allocation_fence) == VK_NOT_READY);
    osvgpu_vulkan_fixture_fail_layout_allocation_after(-1);
    // Success requires the first transition not to have retired, and the fence and
    // semaphore reservations and queue to have been released by the failed submit.
    assert(submit(queue, 1, &allocation_submit, allocation_fence) == VK_SUCCESS);
    assert(fence_status(device, allocation_fence) == VK_SUCCESS);
    assert(reset(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_GENERAL, 0, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    assert(end(command) == VK_SUCCESS);
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkSubmitInfo restore_submit{}; restore_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    restore_submit.commandBufferCount = 1; restore_submit.pCommandBuffers = &command;
    restore_submit.waitSemaphoreCount = 1; restore_submit.pWaitSemaphores = &allocation_semaphore;
    restore_submit.pWaitDstStageMask = &wait_stage;
    assert(submit(queue, 1, &restore_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(reset(command, 0) == VK_SUCCESS);
    free_commands(device, pool, 1, &secondary);
    destroy_semaphore(device, allocation_semaphore, nullptr);
    destroy_fence(device, allocation_fence, nullptr);

    // Equal synchronization2 layouts do not transition or match the tracked layout.
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageMemoryBarrier2 equal_image{};
    equal_image.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    equal_image.srcQueueFamilyIndex = equal_image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    equal_image.image = source_image;
    equal_image.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    equal_image.oldLayout = equal_image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkBufferMemoryBarrier2 buffer_scope{};
    buffer_scope.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
    buffer_scope.srcQueueFamilyIndex = buffer_scope.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buffer_scope.buffer = source_buffer; buffer_scope.size = VK_WHOLE_SIZE;
    VkDependencyInfo equal_info{}; equal_info.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    equal_info.bufferMemoryBarrierCount = 1; equal_info.pBufferMemoryBarriers = &buffer_scope;
    equal_info.imageMemoryBarrierCount = 1; equal_info.pImageMemoryBarriers = &equal_image;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2(command, &equal_info);
    equal_image.oldLayout = equal_image.newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2(command, &equal_info);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL, 0, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end(command) == VK_SUCCESS);
    VkSubmitInfo equal_submit{}; equal_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    equal_submit.commandBufferCount = 1; equal_submit.pCommandBuffers = &command;
    assert(submit(queue, 1, &equal_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(reset(command, 0) == VK_SUCCESS);

    // Reject a second invalid resource barrier before retaining the first.
    for (bool source_scope : {false, true}) {
        const auto reject_scope = [&](auto first, VkDependencyInfo dependency) {
            auto invalid = first;
            const VkAccessFlags2 read = VK_ACCESS_2_TRANSFER_READ_BIT;
            if (source_scope) {
                invalid.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
                invalid.srcAccessMask = read;
            } else {
                invalid.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
                invalid.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
            }
            const decltype(first) barriers[] = {first, invalid};
            if constexpr (std::is_same_v<decltype(first), VkBufferMemoryBarrier2>) {
                dependency.imageMemoryBarrierCount = 0;
                dependency.pImageMemoryBarriers = nullptr;
                dependency.bufferMemoryBarrierCount = 2;
                dependency.pBufferMemoryBarriers = barriers;
            } else {
                dependency.bufferMemoryBarrierCount = 0;
                dependency.pBufferMemoryBarriers = nullptr;
                dependency.imageMemoryBarrierCount = 2;
                dependency.pImageMemoryBarriers = barriers;
            }
            assert(begin(command, &begin_info) == VK_SUCCESS);
            osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(command, &dependency);
            assert(osvgpu_vulkan_fixture_barrier2_record_count(command) == 0);
            assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
            assert(reset(command, 0) == VK_SUCCESS);
        };
        reject_scope(buffer_scope, equal_info);
        reject_scope(equal_image, equal_info);
    }

    // Reject after a valid transition has already changed the submission plan.
    // A subsequent submission must start from the retired GENERAL layout.
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end(command) == VK_SUCCESS);
    VkSubmitInfo rollback_submit{};
    rollback_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    rollback_submit.commandBufferCount = 1;
    rollback_submit.pCommandBuffers = &command;
    assert(submit(queue, 1, &rollback_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED);
    assert(reset(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_GENERAL, 0, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &rollback_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(reset(command, 0) == VK_SUCCESS);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    const auto create_transition_event = reinterpret_cast<PFN_vkCreateEvent>(
        gdpa(device, "vkCreateEvent"));
    const auto destroy_transition_event = reinterpret_cast<PFN_vkDestroyEvent>(
        gdpa(device, "vkDestroyEvent"));
    assert(create_transition_event && destroy_transition_event);
    VkEventCreateInfo transition_event_info{};
    transition_event_info.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    VkEvent transition_event{};
    assert(create_transition_event(device, &transition_event_info, nullptr, &transition_event) ==
        VK_SUCCESS);
    VkImageMemoryBarrier transition{};
    transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    transition.image = source_image;
    transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    osvgpu_vulkan_fixture_cmd_set_event(command, transition_event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    osvgpu_vulkan_fixture_cmd_wait_events(command, 1, &transition_event,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, nullptr, 0, nullptr, 1, &transition);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &rollback_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(reset(command, 0) == VK_SUCCESS);
    destroy_transition_event(device, transition_event, nullptr);

    // A layout mismatch is rejected before any callback-backed byte operation.
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end(command) == VK_SUCCESS);
    const UINT no_work_copy_index = api_expected_copy_index;
    VkSubmitInfo bad_layout_submit{};
    bad_layout_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    bad_layout_submit.commandBufferCount = 1;
    bad_layout_submit.pCommandBuffers = &command;
    assert(submit(queue, 1, &bad_layout_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && api_expected_copy_index == no_work_copy_index);
    assert(reset(command, 0) == VK_SUCCESS);

    assert(begin(command, &begin_info) == VK_SUCCESS);
    VkBufferMemoryBarrier host_source{};
    host_source.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host_source.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    host_source.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    host_source.srcQueueFamilyIndex = host_source.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_source.buffer = source_buffer;
    host_source.size = VK_WHOLE_SIZE;
    barrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 1, &host_source, 0, nullptr);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_HOST_WRITE_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy upload{};
    upload.bufferRowLength = 10;
    upload.bufferImageHeight = 6;
    upload.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    upload.imageExtent = {8, 4, 1};
    copy_buffer_to_image(command, source_buffer, source_image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload);
    barrier_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy2 between{};
    between.sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2;
    between.srcSubresource = between.dstSubresource =
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    between.srcOffset = {1, 1, 0};
    between.dstOffset = {2, 0, 0};
    between.extent = {4, 2, 1};
    VkCopyImageInfo2 between_info{};
    between_info.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2;
    between_info.srcImage = source_image;
    between_info.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    between_info.dstImage = destination_image;
    between_info.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    between_info.regionCount = 1;
    between_info.pRegions = &between;
    VkImageCopy legacy{between.srcSubresource, between.srcOffset, between.dstSubresource,
        between.dstOffset, between.extent};
    legacy.srcOffset = {0, 0, 0}; legacy.dstOffset = {0, 3, 0}; legacy.extent = {1, 1, 1};
    copy_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &legacy);
    VkImageCopy2 between_regions[2] = {between, between};
    between_regions[0].extent.height = between_regions[1].extent.height = 1;
    ++between_regions[1].srcOffset.y;
    ++between_regions[1].dstOffset.y;
    between_info.regionCount = 2;
    between_info.pRegions = between_regions;
    osvgpu_vulkan_fixture_cmd_copy_image2(command, &between_info);

    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy download{};
    download.bufferOffset = 4;
    download.bufferRowLength = 8;
    download.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    download.imageOffset = {2, 0, 0};
    download.imageExtent = {4, 2, 1};
    copy_image_to_buffer(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_buffer, 1, &download);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy2 in_place{};
    in_place.sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2;
    in_place.srcSubresource = in_place.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    in_place.srcOffset = {2, 0, 0};
    in_place.dstOffset = {6, 2, 0};
    in_place.extent = {2, 2, 1};
    VkCopyImageInfo2 in_place_info{};
    in_place_info.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2;
    in_place_info.srcImage = destination_image;
    in_place_info.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    in_place_info.dstImage = destination_image;
    in_place_info.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    in_place_info.regionCount = 1;
    in_place_info.pRegions = &in_place;
    VkImageCopy2 in_place_regions[2] = {in_place, in_place};
    in_place_regions[0].extent.height = in_place_regions[1].extent.height = 1;
    ++in_place_regions[1].srcOffset.y;
    ++in_place_regions[1].dstOffset.y;
    in_place_info.regionCount = 2;
    in_place_info.pRegions = in_place_regions;
    osvgpu_vulkan_fixture_cmd_copy_image2_khr(command, &in_place_info);
    VkImageMemoryBarrier2 readback_transition{};
    readback_transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    readback_transition.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    readback_transition.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    readback_transition.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    readback_transition.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    readback_transition.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    readback_transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    readback_transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    readback_transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    readback_transition.image = destination_image;
    readback_transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkBufferMemoryBarrier2 readback_buffer_scope{};
    readback_buffer_scope.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
    readback_buffer_scope.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    readback_buffer_scope.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    readback_buffer_scope.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
    readback_buffer_scope.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    readback_buffer_scope.srcQueueFamilyIndex = readback_buffer_scope.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    readback_buffer_scope.buffer = destination_buffer;
    readback_buffer_scope.size = VK_WHOLE_SIZE;
    VkDependencyInfo image_dependency{};
    image_dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    image_dependency.imageMemoryBarrierCount = 1;
    image_dependency.pImageMemoryBarriers = &readback_transition;
    image_dependency.bufferMemoryBarrierCount = 1;
    image_dependency.pBufferMemoryBarriers = &readback_buffer_scope;
    const uint32_t mixed_scope_index = osvgpu_vulkan_fixture_barrier2_record_count(command);
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(command, &image_dependency);
    assert(osvgpu_vulkan_fixture_barrier2_record_count(command) == mixed_scope_index + 2);
    assert(osvgpu_vulkan_fixture_barrier2_scope_matches(command, mixed_scope_index,
        VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2));
    assert(osvgpu_vulkan_fixture_barrier2_scope_matches(command, mixed_scope_index + 1,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_ACCESS_2_TRANSFER_READ_BIT, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2));
    VkBufferImageCopy in_place_read{};
    in_place_read.bufferOffset = 20;
    in_place_read.bufferRowLength = 4;
    in_place_read.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    in_place_read.imageOffset = {6, 2, 0};
    in_place_read.imageExtent = {2, 2, 1};
    copy_image_to_buffer(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_buffer, 1, &in_place_read);
    // Retire and inspect the copy operations before any clear can overwrite them.
    barrier_image(command, one_d_image, VK_IMAGE_LAYOUT_PREINITIALIZED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_HOST_WRITE_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy one_d_upload{};
    one_d_upload.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    one_d_upload.imageExtent = {8, 1, 1};
    copy_buffer_to_image(command, source_buffer, one_d_image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &one_d_upload);
    barrier_image(command, one_d_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy one_d_download{};
    one_d_download.bufferOffset = 28;
    one_d_download.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    one_d_download.imageExtent = {8, 1, 1};
    copy_image_to_buffer(command, one_d_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_buffer, 1, &one_d_download);
    barrier_image(command, one_d_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end(command) == VK_SUCCESS);
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command;
    api_expected_copy_count = 17;
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
        api_expected_copy_index == 17);
    assert(map_memory(device, destination_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *copied_image = static_cast<unsigned char *>(mapped);
    for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 8; ++x) {
        unsigned char value = (y == 3 && x == 0) ? 3 : 0xcc;
        if (y < 2 && x >= 2 && x < 6)
            value = static_cast<unsigned char>((((y + 1) * 10 + (x - 1)) * 7 + 3) & 0xff);
        if (y >= 2 && x >= 6)
            value = static_cast<unsigned char>((((y == 2 ? 11 : 21) + (x - 6)) * 7 + 3) & 0xff);
        assert(copied_image[y * 8 + x] == value);
    }
    for (unsigned i = 32; i < 4096; ++i) assert(copied_image[i] == 0xcc);
    unsigned char before_clear_bytes[4096];
    std::memcpy(before_clear_bytes, copied_image, sizeof(before_clear_bytes));
    unmap_memory(device, destination_image_memory);
    assert(map_memory(device, one_d_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    const auto *uploaded_one_d = static_cast<const unsigned char *>(mapped);
    for (unsigned i = 0; i < 8; ++i)
        assert(uploaded_one_d[i] == static_cast<unsigned char>((i * 7 + 3) & 0xff));
    for (unsigned i = 8; i < 4096; ++i) assert(uploaded_one_d[i] == 0xcc);
    unmap_memory(device, one_d_memory);
    assert(map_memory(device, destination_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    const auto *uploaded_readback = static_cast<const unsigned char *>(mapped);
    for (unsigned i = 0; i < 8; ++i)
        assert(uploaded_readback[28 + i] == static_cast<unsigned char>((i * 7 + 3) & 0xff));
    assert(uploaded_readback[27] == 0xd3 && uploaded_readback[36] == 0xd3);
    unmap_memory(device, destination_buffer_memory);
    api_expected_copy_count = 28;
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkImageSubresourceRange clear_range{VK_IMAGE_ASPECT_COLOR_BIT, 0,
        VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    const VkClearColorValue tie_clear_value{{0.5f / 255.0f, 0.0f, 0.0f, 1.0f}};
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    osvgpu_vulkan_fixture_cmd_clear_color_image(command, destination_image, VK_IMAGE_LAYOUT_GENERAL,
        &tie_clear_value, 1, &clear_range);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy tie_read{};
    tie_read.bufferOffset = 36;
    tie_read.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    tie_read.imageExtent = {1, 1, 1};
    copy_image_to_buffer(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_buffer, 1, &tie_read);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkClearColorValue clear_value{{0.5f, 0.0f, 0.0f, 1.0f}};
    osvgpu_vulkan_fixture_cmd_clear_color_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        &clear_value, 1, &clear_range);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    osvgpu_vulkan_fixture_cmd_clear_color_image(command, one_d_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        &clear_value, 1, &clear_range);
    barrier_image(command, one_d_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    copy_image_to_buffer(command, one_d_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_buffer, 1, &one_d_download);
    VkBufferMemoryBarrier host_destination{};
    host_destination.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host_destination.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host_destination.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host_destination.srcQueueFamilyIndex = host_destination.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    host_destination.buffer = destination_buffer;
    host_destination.size = VK_WHOLE_SIZE;
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 1, &host_destination, 0, nullptr);
    assert(end(command) == VK_SUCCESS);
    // Fail a later clear allocation after an earlier clear was staged.
    // No copies, fence completion, image writes or layout transitions may retire.
    VkFence clear_fence{};
    assert(create_fence(device, &fi, nullptr, &clear_fence) == VK_SUCCESS);
    const UINT before_clear_failure = api_resource_count;
    fail_buffer_create_at_count = before_clear_failure + 2;
    assert(submit(queue, 1, &submit_info, clear_fence) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    fail_buffer_create_at_count = 0;
    assert(fence_status(device, clear_fence) == VK_NOT_READY);
    assert(api_expected_copy_index == 17 && api_resource_count == before_clear_failure + 2);
    for (UINT i = before_clear_failure; i < api_resource_count; ++i)
        assert(!api_resources[i].live);
    assert(map_memory(device, destination_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    assert(std::memcmp(mapped, before_clear_bytes, sizeof(before_clear_bytes)) == 0);
    unmap_memory(device, destination_image_memory);
    assert(submit(queue, 1, &submit_info, clear_fence) == VK_SUCCESS &&
        api_expected_copy_index == api_expected_copy_count &&
        fence_status(device, clear_fence) == VK_SUCCESS);
    destroy_fence(device, clear_fence, nullptr);

    // Clear ranges are validated while recording, including every range in a list.
    VkImageSubresourceRange invalid_clear_ranges[2] = {clear_range, clear_range};
    for (unsigned invalid = 0; invalid < 7; ++invalid) {
        invalid_clear_ranges[1] = clear_range;
        switch (invalid) {
        case 0: invalid_clear_ranges[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; break;
        case 1: invalid_clear_ranges[1].baseMipLevel = 1; break;
        case 2: invalid_clear_ranges[1].levelCount = 0; break;
        case 3: invalid_clear_ranges[1].levelCount = 2; break;
        case 4: invalid_clear_ranges[1].baseArrayLayer = 1; break;
        case 5: invalid_clear_ranges[1].layerCount = 0; break;
        case 6: invalid_clear_ranges[1].layerCount = 2; break;
        }
        assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
        osvgpu_vulkan_fixture_cmd_clear_color_image(command, destination_image,
            VK_IMAGE_LAYOUT_GENERAL, &clear_value, 2, invalid_clear_ranges);
        assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
        const UINT before = api_expected_copy_index;
        assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
            api_expected_copy_index == before);
    }
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_clear_color_image(command, destination_image,
        VK_IMAGE_LAYOUT_UNDEFINED, &clear_value, 1, &clear_range);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset(command, 0) == VK_SUCCESS);

    // TRANSFER_SRC is accepted at record time but cannot be used for a clear at submit.
    assert(begin(command, &begin_info) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_clear_color_image(command, destination_image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, &clear_value, 1, &clear_range);
    assert(end(command) == VK_SUCCESS);
    const UINT before_bad_clear_layout = api_expected_copy_index;
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == before_bad_clear_layout);

    // GENERAL is permitted for clear, but this image is tracked as TRANSFER_SRC.
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_clear_color_image(command, destination_image,
        VK_IMAGE_LAYOUT_GENERAL, &clear_value, 1, &clear_range);
    assert(end(command) == VK_SUCCESS);
    const auto before_layout_mismatch = trace;
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == before_bad_clear_layout && trace == before_layout_mismatch);

    // Validate the full region list before recording any work.  The valid
    // first region must not survive the malformed second region.
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    VkImageCopy2 invalid_regions[2]{};
    invalid_regions[0] = between;
    invalid_regions[1] = between;
    invalid_regions[1].sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2;
    // Legal chains are skipped (test_vulkan_transfer2); a looping one is refused.
    VkBaseInStructure looping_node{static_cast<VkStructureType>(0x7fff0001), nullptr};
    looping_node.pNext = &looping_node;
    invalid_regions[1].pNext = &looping_node;
    VkCopyImageInfo2 invalid_info = between_info;
    invalid_info.regionCount = 2;
    invalid_info.pRegions = invalid_regions;
    osvgpu_vulkan_fixture_cmd_copy_image2(command, &invalid_info);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
    const UINT before_invalid_image2_submit = api_expected_copy_index;
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == before_invalid_image2_submit);
    assert(reset(command, 0) == VK_SUCCESS);

    const auto aliases = {osvgpu_vulkan_fixture_cmd_copy_image2,
        osvgpu_vulkan_fixture_cmd_copy_image2_khr};
    for (auto alias : aliases) {
        for (int failure = -1; failure < 4; ++failure) {
            assert(begin(command, &begin_info) == VK_SUCCESS);
            VkCopyImageInfo2 test = between_info;
            VkImageCopy2 overlap[2] = {in_place_regions[0], in_place_regions[1]};
            if (failure == -1) test.regionCount = 0;
            if (failure == 3) {
                test = in_place_info;
                overlap[0].srcOffset = {0, 0, 0}; overlap[0].dstOffset = {4, 0, 0};
                overlap[1].srcOffset = {4, 0, 0}; overlap[1].dstOffset = {6, 2, 0};
                test.pRegions = overlap;
            }
            const UINT allocated = image_allocator_state.allocated;
            const UINT freed = image_allocator_state.freed;
            if (failure >= 0 && failure < 3) device_allocation_fail_countdown = failure;
            alias(command, &test);
            device_allocation_fail_countdown = -1;
            assert(end(command) == (failure >= 0 && failure < 3 ?
                VK_ERROR_OUT_OF_HOST_MEMORY : VK_ERROR_INITIALIZATION_FAILED));
            const UINT before = api_expected_copy_index;
            assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) ==
                VK_ERROR_INITIALIZATION_FAILED && api_expected_copy_index == before);
            assert(reset(command, 0) == VK_SUCCESS);
            assert(image_allocator_state.allocated - allocated == image_allocator_state.freed - freed +
                (failure >= 0 && failure < 3 ? 1u : 0u));
        }
    }

    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *source_image_base = static_cast<unsigned char *>(mapped) + 4096;
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 8; ++x)
            assert(source_image_base[y * 8 + x] ==
                static_cast<unsigned char>(((y * 10 + x) * 7 + 3) & 0xff));
    for (unsigned i = 0; i < 4096; ++i) assert(static_cast<unsigned char *>(mapped)[i] == 0xcc);
    for (unsigned i = 4128; i < 8192; ++i) assert(static_cast<unsigned char *>(mapped)[i] == 0xcc);
    unmap_memory(device, source_image_memory);
    assert(map_memory(device, destination_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *destination_image_base = static_cast<unsigned char *>(mapped);
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            assert(destination_image_base[y * 8 + x] == 128);
        }
    }
    for (unsigned i = 32; i < 4096; ++i) assert(destination_image_base[i] == 0xcc);
    unmap_memory(device, destination_image_memory);
    assert(map_memory(device, one_d_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *one_d_base = static_cast<unsigned char *>(mapped);
    for (unsigned i = 0; i < 8; ++i)
        assert(one_d_base[i] == 128);
    for (unsigned i = 8; i < 4096; ++i) assert(one_d_base[i] == 0xcc);
    unmap_memory(device, one_d_memory);
    assert(map_memory(device, destination_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *output = static_cast<unsigned char *>(mapped);
    for (unsigned i = 0; i < 40; ++i) {
        unsigned char value = 0xd3;
        if (i >= 4 && i < 8) value = static_cast<unsigned char>(((11 + i - 4) * 7 + 3) & 0xff);
        if (i >= 12 && i < 16) value = static_cast<unsigned char>(((21 + i - 12) * 7 + 3) & 0xff);
        if (i >= 20 && i < 22) value = static_cast<unsigned char>(((11 + i - 20) * 7 + 3) & 0xff);
        if (i >= 24 && i < 26) value = static_cast<unsigned char>(((21 + i - 24) * 7 + 3) & 0xff);
        if (i >= 28 && i < 36) value = 128;
        if (i == 36) value = 1;
        assert(output[i] == value);
    }
    for (unsigned i = 40; i < 4096; ++i) assert(output[i] == 0xd3);
    unmap_memory(device, destination_buffer_memory);

    struct clear_conversion_case {
        float input;
        unsigned char expected;
    };
    const clear_conversion_case conversion_cases[] = {
        {-0.25f, 0},
        {0.49999997f, 127},
        {0.5f, 128},
        {0.50000006f, 128},
        {1.25f, 255},
    };
    bool first_clear = true;
    for (const auto &conversion : conversion_cases) {
        assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
        if (first_clear) {
            barrier_image(command, one_d_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
            first_clear = false;
        }
        const VkClearColorValue input{{conversion.input, 0.0f, 0.0f, 1.0f}};
        osvgpu_vulkan_fixture_cmd_clear_color_image(command, one_d_image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &input, 1, &clear_range);
        assert(end(command) == VK_SUCCESS);
        api_expected_copy_count = 1;
        api_expected_copy_index = 0;
        api_expected_copies[0] = {0, 0, 8};
        assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
            api_expected_copy_index == 1);
        assert(map_memory(device, one_d_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        const auto *clear_bytes = static_cast<const unsigned char *>(mapped);
        for (unsigned i = 0; i < 8; ++i) assert(clear_bytes[i] == conversion.expected);
        for (unsigned i = 8; i < 4096; ++i) assert(clear_bytes[i] == 0xcc);
        unmap_memory(device, one_d_memory);
    }
    // Infinities clamp like other values; NaN has no defined conversion and
    // becomes zero.
    const struct { float input; unsigned char expected; } nonfinite[] = {
        {std::numeric_limits<float>::infinity(), 255},
        {std::numeric_limits<float>::quiet_NaN(), 0},
        {-std::numeric_limits<float>::infinity(), 0}};
    for (const auto &conversion : nonfinite) {
        assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
        const VkClearColorValue input{{conversion.input, 0.0f, 0.0f, 1.0f}};
        osvgpu_vulkan_fixture_cmd_clear_color_image(command, one_d_image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &input, 1, &clear_range);
        assert(end(command) == VK_SUCCESS);
        api_expected_copy_count = 1;
        api_expected_copy_index = 0;
        api_expected_copies[0] = {0, 0, 8};
        assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
            api_expected_copy_index == 1);
        assert(map_memory(device, one_d_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        const auto *clear_bytes = static_cast<const unsigned char *>(mapped);
        for (unsigned i = 0; i < 8; ++i) assert(clear_bytes[i] == conversion.expected);
        for (unsigned i = 8; i < 4096; ++i) assert(clear_bytes[i] == 0xcc);
        unmap_memory(device, one_d_memory);
    }
    std::puts("PASS fixture clear-color conversion: clamping, half-step, nonfinite values and byte guards");

    // Run blits after the legacy image bytes and readback have been checked.
    // The new output occupies only the expanded destination buffer tail.
    // Three 8x4 blits, each one packet per destination row from its staging
    // buffer into the destination, then four rows of the readback copy.
    api_expected_copy_count = 16;
    api_expected_copy_index = 0;
    for (unsigned pass = 0; pass < 3; ++pass)
        for (UINT y = 0; y < 4; ++y)
            api_expected_copies[pass * 4 + y] = {y * 8, y * 8, 8};
    api_expected_copies[12] = {0, 40, 8};
    api_expected_copies[13] = {8, 48, 8};
    api_expected_copies[14] = {16, 56, 8};
    api_expected_copies[15] = {24, 64, 8};
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageBlit legacy_blit{};
    legacy_blit.srcSubresource = legacy_blit.dstSubresource =
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    legacy_blit.srcOffsets[0] = {4, 0, 0}; legacy_blit.srcOffsets[1] = {0, 2, 1};
    legacy_blit.dstOffsets[0] = {0, 0, 0}; legacy_blit.dstOffsets[1] = {8, 4, 1};
    blit_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &legacy_blit,
        VK_FILTER_NEAREST);
    legacy_blit.srcOffsets[0] = {-1, 0, 0};
    VkImageBlit2 blit2_region{};
    blit2_region.sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2;
    blit2_region.srcSubresource = blit2_region.dstSubresource =
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit2_region.srcOffsets[0] = {0, 0, 0}; blit2_region.srcOffsets[1] = {4, 2, 1};
    blit2_region.dstOffsets[0] = {0, 0, 0}; blit2_region.dstOffsets[1] = {8, 4, 1};
    VkBlitImageInfo2 blit2_info{};
    blit2_info.sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2;
    blit2_info.srcImage = source_image;
    blit2_info.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    blit2_info.dstImage = destination_image;
    blit2_info.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    blit2_info.regionCount = 1; blit2_info.pRegions = &blit2_region;
    blit2_info.filter = VK_FILTER_NEAREST;
    osvgpu_vulkan_fixture_cmd_blit_image2(command, &blit2_info);
    blit2_region.srcOffsets[1] = {0, 2, 1};
    VkImageBlit2KHR blit2_khr_region{};
    blit2_khr_region.sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2_KHR;
    blit2_khr_region.srcSubresource = blit2_khr_region.dstSubresource =
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit2_khr_region.srcOffsets[0] = {4, 0, 0}; blit2_khr_region.srcOffsets[1] = {0, 2, 1};
    blit2_khr_region.dstOffsets[0] = {0, 0, 0}; blit2_khr_region.dstOffsets[1] = {8, 4, 1};
    VkBlitImageInfo2KHR blit2_khr_info{};
    blit2_khr_info.sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2_KHR;
    blit2_khr_info.srcImage = source_image;
    blit2_khr_info.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    blit2_khr_info.dstImage = destination_image;
    blit2_khr_info.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    blit2_khr_info.regionCount = 1; blit2_khr_info.pRegions = &blit2_khr_region;
    blit2_khr_info.filter = VK_FILTER_NEAREST;
    osvgpu_vulkan_fixture_cmd_blit_image2_khr(command, &blit2_khr_info);
    blit2_khr_region.srcOffsets[0] = {-1, 0, 0};
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy blit_read{};
    blit_read.bufferOffset = 40;
    blit_read.bufferRowLength = 8;
    blit_read.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit_read.imageExtent = {8, 4, 1};
    copy_image_to_buffer(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_buffer, 1, &blit_read);
    VkBufferMemoryBarrier blit_host_destination{};
    blit_host_destination.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    blit_host_destination.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    blit_host_destination.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    blit_host_destination.srcQueueFamilyIndex = blit_host_destination.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    blit_host_destination.buffer = destination_buffer;
    blit_host_destination.size = VK_WHOLE_SIZE;
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 1, &blit_host_destination, 0, nullptr);
    assert(end(command) == VK_SUCCESS);
    VkSubmitInfo blit_submit{};
    blit_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    blit_submit.commandBufferCount = 1;
    blit_submit.pCommandBuffers = &command;
    assert(submit(queue, 1, &blit_submit, VK_NULL_HANDLE) == VK_SUCCESS &&
        api_expected_copy_index == api_expected_copy_count);
    assert(map_memory(device, destination_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    output = static_cast<unsigned char *>(mapped);
    for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 8; ++x) {
        const unsigned sx = 3 - x / 2;
        const unsigned sy = y / 2;
        assert(output[40 + y * 8 + x] == static_cast<unsigned char>(((sy * 10 + sx) * 7 + 3) & 0xff));
    }
    for (unsigned i = 72; i < 4096; ++i) assert(output[i] == 0xd3);
    unmap_memory(device, destination_buffer_memory);
    std::puts("PASS nearest R8 blit scaling/flips, legacy/core/KHR snapshots, exact readback and guards");

    // A separate readback observes a non-integral downscale with source Y
    // and destination X reversed. Preserve the destination bytes outside it.
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageBlit downscale{};
    downscale.srcSubresource = downscale.dstSubresource =
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    downscale.srcOffsets[0] = {0, 2, 0};
    downscale.srcOffsets[1] = {4, 0, 1};
    downscale.dstOffsets[0] = {3, 0, 0};
    downscale.dstOffsets[1] = {0, 2, 1};
    blit_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &downscale,
        VK_FILTER_NEAREST);
    barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    blit_read.imageExtent = {8, 4, 1};
    copy_image_to_buffer(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_buffer, 1, &blit_read);
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 1, &blit_host_destination, 0, nullptr);
    const UINT downscale_source_x[] = {0, 2, 3};
    api_expected_copy_count = 6;
    api_expected_copy_index = 0;
    for (UINT y = 0; y < 2; ++y)
        api_expected_copies[y] = {y * 3, y * 8, 3};
    for (UINT y = 0; y < 4; ++y)
        api_expected_copies[2 + y] = {y * 8, 40 + y * 8, 8};
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &blit_submit, VK_NULL_HANDLE) == VK_SUCCESS &&
        api_expected_copy_index == api_expected_copy_count);
    assert(map_memory(device, destination_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    output = static_cast<unsigned char *>(mapped);
    for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 8; ++x) {
        const bool downscaled = y < 2 && x < 3;
        const unsigned sx = downscaled ? downscale_source_x[2 - x] : 3 - x / 2;
        const unsigned sy = downscaled ? 1 - y : y / 2;
        assert(output[40 + y * 8 + x] == static_cast<unsigned char>(((sy * 10 + sx) * 7 + 3) & 0xff));
    }
    for (unsigned i = 72; i < 4096; ++i) assert(output[i] == 0xd3);
    unmap_memory(device, destination_buffer_memory);
    std::puts("PASS nearest R8 blit non-integral downscale and reversed source Y/destination X");

    // Each adapter allocation and the saved command storage must unwind on failure.
    blit2_region.srcOffsets[1] = {4, 2, 1};
    for (int alias = 0; alias < 2; ++alias) {
        for (int failure = 0; failure < 3; ++failure) {
            assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
            const UINT allocated = image_allocator_state.allocated;
            const UINT freed = image_allocator_state.freed;
            device_allocation_fail_countdown = failure;
            if (alias) osvgpu_vulkan_fixture_cmd_blit_image2_khr(command, &blit2_info);
            else osvgpu_vulkan_fixture_cmd_blit_image2(command, &blit2_info);
            device_allocation_fail_countdown = -1;
            assert(end(command) == VK_ERROR_OUT_OF_HOST_MEMORY);
            const UINT before = api_expected_copy_index;
            assert(submit(queue, 1, &blit_submit, VK_NULL_HANDLE) ==
                VK_ERROR_INITIALIZATION_FAILED && api_expected_copy_index == before);
            assert(reset(command, 0) == VK_SUCCESS);
            assert(image_allocator_state.allocated - allocated ==
                image_allocator_state.freed - freed + 1);
        }
    }

    // Reject out-of-bounds endpoints and same-image overlap while recording.
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    VkImageBlit bad_blit{};
    bad_blit.srcSubresource = bad_blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bad_blit.srcOffsets[0] = {0, 0, 0}; bad_blit.srcOffsets[1] = {9, 2, 1};
    bad_blit.dstOffsets[0] = {0, 0, 0}; bad_blit.dstOffsets[1] = {8, 4, 1};
    blit_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bad_blit, VK_FILTER_NEAREST);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    bad_blit.srcOffsets[1] = {4, 2, 1};
    bad_blit.dstOffsets[0] = {2, 0, 0}; bad_blit.dstOffsets[1] = {6, 4, 1};
    blit_image(command, destination_image, VK_IMAGE_LAYOUT_GENERAL,
        destination_image, VK_IMAGE_LAYOUT_GENERAL, 1, &bad_blit, VK_FILTER_NEAREST);
    assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
    assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
    bad_blit.srcOffsets[0] = {0, 0, 0}; bad_blit.srcOffsets[1] = {4, 2, 1};
    bad_blit.dstOffsets[0] = {0, 0, 0}; bad_blit.dstOffsets[1] = {8, 4, 1};
    blit_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination_image, VK_IMAGE_LAYOUT_GENERAL, 1, &bad_blit, VK_FILTER_NEAREST);
    assert(end(command) == VK_SUCCESS);
    const UINT copies_before_bad_layout = api_expected_copy_index;
    assert(submit(queue, 1, &blit_submit, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == copies_before_bad_layout);
    assert(reset(command, 0) == VK_SUCCESS);
    api_expected_copy_count = api_expected_copy_index = 0;

    // Copy Commands 2 buffer/image adapters are fixture-only and reuse the
    // existing legacy transfer recorder while preserving independent bytes.
    auto make_copy2_regions = [] {
        VkBufferImageCopy2 regions[2]{};
        for (auto &region : regions) {
            region.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {2, 1, 1};
        }
        regions[0].bufferOffset = 32;
        regions[0].bufferRowLength = 4;
        regions[0].imageOffset = {0, 0, 0};
        regions[1].bufferOffset = 36;
        regions[1].bufferRowLength = 4;
        regions[1].imageOffset = {4, 3, 0};
        return std::array<VkBufferImageCopy2, 2>{{regions[0], regions[1]}};
    };
    auto copy2_regions = make_copy2_regions();
    VkCopyBufferToImageInfo2 upload2{};
    upload2.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2;
    upload2.srcBuffer = source_buffer;
    upload2.dstImage = destination_image;
    upload2.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    upload2.regionCount = 2;
    upload2.pRegions = copy2_regions.data();
    VkCopyImageToBufferInfo2 download2{};
    download2.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2;
    download2.srcImage = destination_image;
    download2.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    download2.dstBuffer = destination_buffer;
    download2.regionCount = 2;
    download2.pRegions = copy2_regions.data();
    // These fixture resources use the same legacy usage/layout setup as the
    // existing transfer cases. Restore their independently seeded payloads.
    assert(map_memory(device, source_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *copy2_source = static_cast<unsigned char *>(mapped);
    for (unsigned i = 0; i < 8; ++i) copy2_source[32 + i] = static_cast<unsigned char>(0x31 + i);
    unmap_memory(device, source_buffer_memory);
    for (bool use_khr : {false, true}) {
        assert(map_memory(device, destination_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        auto *copy2_image = static_cast<unsigned char *>(mapped);
        for (unsigned i = 0; i < 32; ++i) copy2_image[i] = 0xcc;
        unmap_memory(device, destination_image_memory);
        api_expected_copies[0] = {32, 0, 2};
        api_expected_copies[1] = {36, 28, 2};
        api_expected_copies[2] = {0, 32, 2};
        api_expected_copies[3] = {28, 36, 2};
        api_expected_copy_count = 4;
        api_expected_copy_index = 0;
        copy2_payload_expected[0] = {32, 0, 2};
        copy2_payload_expected[1] = {36, 28, 2};
        copy2_payload_expected[2] = {0, 32, 2};
        copy2_payload_expected[3] = {28, 36, 2};
        copy2_payload_count = 4;
        copy2_payload_index = 0;
        assert(map_memory(device, destination_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        std::memset(mapped, 0xd3, 4096);
        unmap_memory(device, destination_buffer_memory);
        copy2_payload_mode = true;
        assert(begin(command, &begin_info) == VK_SUCCESS);
        barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        if (use_khr)
            osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command, &upload2);
        else
            osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &upload2);
        barrier_image(command, destination_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        if (use_khr)
            osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command, &download2);
        else
            osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &download2);
        assert(end(command) == VK_SUCCESS);
        simulate_ranged_copy = true;
        assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
            api_expected_copy_index == 4 && copy2_payload_index == 4);
        simulate_ranged_copy = false;
        copy2_payload_mode = false;
        assert(map_memory(device, destination_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        copy2_image = static_cast<unsigned char *>(mapped);
        for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 8; ++x) {
            unsigned char expected = 0xcc;
            if (y == 0 && x < 2) expected = static_cast<unsigned char>(0x31 + x);
            if (y == 3 && x >= 4 && x < 6) expected = static_cast<unsigned char>(0x35 + x - 4);
            assert(copy2_image[y * 8 + x] == expected);
        }
        for (unsigned i = 32; i < 4096; ++i) assert(copy2_image[i] == 0xcc);
        unmap_memory(device, destination_image_memory);
        assert(map_memory(device, destination_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        output = static_cast<unsigned char *>(mapped);
        for (unsigned i = 0; i < 128; ++i) {
            unsigned char expected = 0xd3;
            if (i == 32) expected = 0x31;
            if (i == 33) expected = 0x32;
            if (i == 36) expected = 0x35;
            if (i == 37) expected = 0x36;
            assert(output[i] == expected);
        }
        for (unsigned i = 128; i < 4096; ++i) assert(output[i] == 0xd3);
        unmap_memory(device, destination_buffer_memory);
        assert(reset(command, 0) == VK_SUCCESS);
    }
    // Invalid top-level and region metadata, a malformed later region, and
    // allocator failure must leave no partially recorded transfer.
    VkBaseInStructure loop2{static_cast<VkStructureType>(0x7fff0002), nullptr};
    loop2.pNext = &loop2;
    for (int direction = 0; direction < 2; ++direction) {
        for (int alias = 0; alias < 2; ++alias) {
            assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
            if (direction == 0) {
                auto info = upload2;
                auto bad = copy2_regions;
                bad[1].pNext = &loop2;
                info.pRegions = bad.data();
                if (!alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &info);
                else osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command,
                    reinterpret_cast<const VkCopyBufferToImageInfo2KHR *>(&info));
            } else {
                auto info = download2;
                auto bad = copy2_regions;
                bad[1].sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2;
                info.pRegions = bad.data();
                if (!alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &info);
                else osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command,
                    reinterpret_cast<const VkCopyImageToBufferInfo2KHR *>(&info));
            }
            assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
            assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
            if (!alias && direction == 0) {
                auto info = upload2; info.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2;
                osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &info);
            } else if (!alias) {
                auto info = download2; info.pNext = &loop2;
                osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &info);
            } else if (direction == 0) {
                auto info = upload2; info.regionCount = 2; info.pRegions = nullptr;
                osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command,
                    reinterpret_cast<const VkCopyBufferToImageInfo2KHR *>(&info));
            } else {
                auto info = download2; info.regionCount = 0;
                osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command,
                    reinterpret_cast<const VkCopyImageToBufferInfo2KHR *>(&info));
            }
            assert(end(command) == VK_ERROR_INITIALIZATION_FAILED);
            assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
            const int allocation_failures[] = {0, 1, 2};
            for (int fail_after : allocation_failures) {
                device_allocation_fail_countdown = fail_after;
                if (direction == 0) {
                    if (!alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &upload2);
                    else osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command,
                        reinterpret_cast<const VkCopyBufferToImageInfo2KHR *>(&upload2));
                } else {
                    if (!alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &download2);
                    else osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command,
                        reinterpret_cast<const VkCopyImageToBufferInfo2KHR *>(&download2));
                }
                device_allocation_fail_countdown = -1;
                assert(end(command) == VK_ERROR_OUT_OF_HOST_MEMORY);
                const UINT copies_before = api_expected_copy_index;
                assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) ==
                    VK_ERROR_INITIALIZATION_FAILED && api_expected_copy_index == copies_before);
                assert(reset(command, 0) == VK_SUCCESS && begin(command, &begin_info) == VK_SUCCESS);
            }
        }
    }
    assert(reset(command, 0) == VK_SUCCESS);
    assert(map_memory(device, source_buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    source_bytes = static_cast<unsigned char *>(mapped);
    for (unsigned i = 40; i < 4096; ++i) assert(source_bytes[i] == 0xa7);
    unmap_memory(device, source_buffer_memory);

    // Distinct images sharing an allocation must compare all source rows with
    // all destination rows, even when their pitches and region sizes differ.
    VkImageCreateInfo alias_info = image_info;
    alias_info.extent = {4, 8, 1};
    VkImage shared_image{};
    assert(create_image(device, &alias_info, nullptr, &shared_image) == VK_SUCCESS);
    assert(bind_image(device, shared_image, source_image_memory, 4096) == VK_SUCCESS);
    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *shared_bytes = static_cast<unsigned char *>(mapped);
    for (unsigned i = 0; i < 32; ++i) shared_bytes[4096 + i] = static_cast<unsigned char>(i + 1);
    unmap_memory(device, source_image_memory);
    assert(begin(command, &begin_info) == VK_SUCCESS);
    barrier_image(command, shared_image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
        0, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(reset(command, 0) == VK_SUCCESS);
    VkImageCopy2 shared_regions[2]{};
    for (auto &region : shared_regions) {
        region.sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2;
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    }
    shared_regions[0].srcOffset = {0, 0, 0};
    shared_regions[0].dstOffset = {0, 4, 0};
    shared_regions[0].extent = {2, 1, 1};
    shared_regions[1].srcOffset = {4, 0, 0};
    shared_regions[1].dstOffset = {0, 6, 0};
    shared_regions[1].extent = {1, 2, 1};
    VkCopyImageInfo2 shared_info = between_info;
    shared_info.srcImage = source_image;
    shared_info.dstImage = shared_image;
    shared_info.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    shared_info.pRegions = shared_regions;
    api_expected_copy_index = 17;
    simulate_ranged_copy = true;
    api_expected_copies[17] = {0, 16, 2};
    api_expected_copies[18] = {4, 24, 1};
    api_expected_copies[19] = {12, 28, 1};
    api_expected_copy_count = 20;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_copy_image2(command, &shared_info);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(reset(command, 0) == VK_SUCCESS);
    // Region 0 writes bytes that region 1 reads; individual pairs are disjoint.
    shared_regions[0].dstOffset = {0, 1, 0};
    const UINT before_shared_reject = api_expected_copy_index;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    osvgpu_vulkan_fixture_cmd_copy_image2_khr(command, &shared_info);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == before_shared_reject);
    assert(reset(command, 0) == VK_SUCCESS);
    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    shared_bytes = static_cast<unsigned char *>(mapped);
    for (unsigned i = 0; i < 8192; ++i) {
        unsigned char expected_byte = 0xcc;
        if (i >= 4096 && i < 4128) expected_byte = static_cast<unsigned char>(i - 4096 + 1);
        if (i == 4112) expected_byte = 1;
        if (i == 4113) expected_byte = 2;
        if (i == 4120) expected_byte = 5;
        if (i == 4124) expected_byte = 13;
        assert(shared_bytes[i] == expected_byte);
    }
    unmap_memory(device, source_image_memory);
    // Buffer and image share the same backing. Each paired region is
    // disjoint, but region zero's image rows overlap region one's buffer.
    // Pitches differ (8 and 4 bytes). Both bindings start at byte 4096
    // of the allocation. The first destination touches the second source
    // only in the rejected submission.
    VkImageBlit shared_blits[2]{};
    for (auto &region : shared_blits)
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    shared_blits[0].srcOffsets[1] = {2, 1, 1};
    shared_blits[0].dstOffsets[0] = {0, 1, 0};
    shared_blits[0].dstOffsets[1] = {2, 2, 1};
    shared_blits[1].srcOffsets[0] = {4, 0, 0};
    shared_blits[1].srcOffsets[1] = {5, 2, 1};
    shared_blits[1].dstOffsets[0] = {0, 6, 0};
    shared_blits[1].dstOffsets[1] = {1, 8, 1};
    unsigned char before_blit[32];
    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memcpy(before_blit, static_cast<unsigned char *>(mapped) + 4096, sizeof(before_blit));
    unmap_memory(device, source_image_memory);
    const UINT blit_trace_start = api_expected_copy_index;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    blit_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        shared_image, VK_IMAGE_LAYOUT_GENERAL, 2, shared_blits, VK_FILTER_NEAREST);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
        api_expected_copy_index == blit_trace_start);
    assert(reset(command, 0) == VK_SUCCESS);
    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    assert(std::memcmp(static_cast<unsigned char *>(mapped) + 4096, before_blit, sizeof(before_blit)) == 0);
    unmap_memory(device, source_image_memory);

    shared_blits[0].dstOffsets[0] = {2, 4, 0};
    shared_blits[0].dstOffsets[1] = {4, 5, 1};
    shared_blits[1].dstOffsets[0].x = 1;
    shared_blits[1].dstOffsets[1].x = 2;
    // One packet per destination row, from the staging buffer.
    api_expected_copies[blit_trace_start] = {0, 18, 2};
    api_expected_copies[blit_trace_start + 1] = {2, 25, 1};
    api_expected_copies[blit_trace_start + 2] = {3, 29, 1};
    api_expected_copy_count = blit_trace_start + 3;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    blit_image(command, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        shared_image, VK_IMAGE_LAYOUT_GENERAL, 2, shared_blits, VK_FILTER_NEAREST);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
        api_expected_copy_index == api_expected_copy_count);
    assert(reset(command, 0) == VK_SUCCESS);
    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    shared_bytes = static_cast<unsigned char *>(mapped);
    for (unsigned i = 0; i < sizeof(before_blit); ++i) {
        unsigned source = i;
        if (i == 18) source = 0;
        if (i == 19) source = 1;
        if (i == 25) source = 4;
        if (i == 29) source = 12;
        assert(shared_bytes[4096 + i] == before_blit[source]);
    }
    std::memcpy(shared_bytes + 4096, before_blit, sizeof(before_blit));
    unmap_memory(device, source_image_memory);
    api_expected_copy_count = api_expected_copy_index = blit_trace_start;
    std::puts("PASS nearest R8 blit shared backing: cross-region rejection and disjoint byte guards");

    VkImageBlit same_image_blit{};
    same_image_blit.srcSubresource = same_image_blit.dstSubresource =
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    same_image_blit.srcOffsets[1] = {2, 1, 1};
    same_image_blit.dstOffsets[0] = {2, 7, 0};
    same_image_blit.dstOffsets[1] = {4, 8, 1};
    api_expected_copies[blit_trace_start] = {0, 30, 2};
    api_expected_copy_count = blit_trace_start + 1;
    assert(begin(command, &begin_info) == VK_SUCCESS);
    blit_image(command, shared_image, VK_IMAGE_LAYOUT_GENERAL,
        shared_image, VK_IMAGE_LAYOUT_GENERAL, 1, &same_image_blit, VK_FILTER_NEAREST);
    assert(end(command) == VK_SUCCESS);
    assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
        api_expected_copy_index == api_expected_copy_count);
    assert(reset(command, 0) == VK_SUCCESS);
    assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    shared_bytes = static_cast<unsigned char *>(mapped) + 4096;
    assert(std::memcmp(shared_bytes, before_blit, 30) == 0);
    assert(shared_bytes[30] == before_blit[0] && shared_bytes[31] == before_blit[1]);
    std::memcpy(shared_bytes, before_blit, sizeof(before_blit));
    unmap_memory(device, source_image_memory);
    api_expected_copy_count = api_expected_copy_index = blit_trace_start;
    std::puts("PASS nearest R8 blit disjoint same-image regions");

    VkBuffer shared_buffer{};
    assert(create_buffer(device, &buffer_info, nullptr, &shared_buffer) == VK_SUCCESS);
    assert(bind_buffer(device, shared_buffer, source_image_memory, 4096) == VK_SUCCESS);
    auto shared_buffer_regions = make_copy2_regions();
    shared_buffer_regions[0].bufferOffset = 0;
    shared_buffer_regions[1].bufferOffset = 4;
    shared_buffer_regions[0].imageOffset = {0, 1, 0};
    shared_buffer_regions[1].imageOffset = {0, 2, 0};
    auto shared_upload = upload2;
    shared_upload.srcBuffer = shared_buffer;
    shared_upload.dstImage = shared_image;
    shared_upload.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    shared_upload.pRegions = shared_buffer_regions.data();
    auto shared_download = download2;
    shared_download.srcImage = shared_image;
    shared_download.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    shared_download.dstBuffer = shared_buffer;
    shared_download.pRegions = shared_buffer_regions.data();
    for (int direction = 0; direction < 2; ++direction) {
        for (int alias = 0; alias < 2; ++alias) {
            assert(begin(command, &begin_info) == VK_SUCCESS);
            if (!direction && !alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &shared_upload);
            if (!direction && alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command, &shared_upload);
            if (direction && !alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &shared_download);
            if (direction && alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command, &shared_download);
            assert(end(command) == VK_SUCCESS);
            const UINT before = api_expected_copy_index;
            assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
                api_expected_copy_index == before);
            assert(reset(command, 0) == VK_SUCCESS);
        }
    }
    shared_buffer_regions[0].imageOffset = {0, 4, 0};
    shared_buffer_regions[1].imageOffset = {0, 6, 0};
    for (int direction = 0; direction < 2; ++direction) {
        for (int alias = 0; alias < 2; ++alias) {
            api_expected_copy_index = 20;
            api_expected_copy_count = 22;
            api_expected_copies[20] = direction ? api_expected_copy{16, 0, 2} : api_expected_copy{0, 16, 2};
            api_expected_copies[21] = direction ? api_expected_copy{24, 4, 2} : api_expected_copy{4, 24, 2};
            assert(begin(command, &begin_info) == VK_SUCCESS);
            if (!direction && !alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &shared_upload);
            if (!direction && alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command, &shared_upload);
            if (direction && !alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &shared_download);
            if (direction && alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command, &shared_download);
            assert(end(command) == VK_SUCCESS);
            assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS && api_expected_copy_index == 22);
            assert(reset(command, 0) == VK_SUCCESS);
        }
    }
    api_expected_copy_index = 20;
    // Region one's buffer row overlaps region zero's second image row,
    // while each paired region is disjoint.
    shared_buffer_regions[0].bufferOffset = 0;
    shared_buffer_regions[0].bufferRowLength = 8;
    shared_buffer_regions[0].imageOffset = {0, 4, 0};
    shared_buffer_regions[0].imageExtent = {2, 2, 1};
    shared_buffer_regions[1].bufferOffset = 20;
    shared_buffer_regions[1].bufferRowLength = 8;
    shared_buffer_regions[1].imageOffset = {0, 7, 0};
    shared_buffer_regions[1].imageExtent = {2, 1, 1};
    const UINT saved_copy_index = api_expected_copy_index;
    const UINT saved_copy_count = api_expected_copy_count;
    api_expected_copy saved_copies[std::size(api_expected_copies)];
    std::memcpy(saved_copies, api_expected_copies, sizeof(saved_copies));
    const bool saved_simulate_ranged_copy = simulate_ranged_copy;
    for (int direction = 0; direction < 2; ++direction) {
        for (int alias = 0; alias < 2; ++alias) {
            assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
            shared_bytes = static_cast<unsigned char *>(mapped);
            std::memcpy(shared_bytes + 4096, "0123456789abcdefghijklmnopqrstuv", 32);
            unmap_memory(device, source_image_memory);
            assert(begin(command, &begin_info) == VK_SUCCESS);
            if (!direction && !alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &shared_upload);
            if (!direction && alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command, &shared_upload);
            if (direction && !alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &shared_download);
            if (direction && alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command, &shared_download);
            assert(end(command) == VK_SUCCESS);
            const UINT before = api_expected_copy_index;
            assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_INITIALIZATION_FAILED &&
                api_expected_copy_index == before);
            assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
            shared_bytes = static_cast<unsigned char *>(mapped);
            assert(!std::memcmp(shared_bytes + 4096, "0123456789abcdefghijklmnopqrstuv", 32));
            unmap_memory(device, source_image_memory);
            assert(reset(command, 0) == VK_SUCCESS);
        }
    }
    // The buffer spans below live entirely in each row's padding. Their
    // enclosing row-stride ranges intersect, but the copied byte intervals do
    // not; both directions and aliases must accept the transfer and preserve
    // the surrounding backing bytes.
    shared_buffer_regions[0].bufferOffset = 8;
    shared_buffer_regions[0].bufferRowLength = 12;
    shared_buffer_regions[0].imageOffset = {0, 3, 0};
    shared_buffer_regions[0].imageExtent = {2, 2, 1};
    shared_buffer_regions[1].bufferOffset = 0;
    shared_buffer_regions[1].bufferRowLength = 4;
    shared_buffer_regions[1].imageOffset = {0, 7, 0};
    shared_buffer_regions[1].imageExtent = {2, 1, 1};
    for (int direction = 0; direction < 2; ++direction) {
        for (int alias = 0; alias < 2; ++alias) {
            api_expected_copy_index = 22;
            api_expected_copy_count = 25;
            api_expected_copies[22] = direction ? api_expected_copy{12, 8, 2} : api_expected_copy{8, 12, 2};
            api_expected_copies[23] = direction ? api_expected_copy{16, 20, 2} : api_expected_copy{20, 16, 2};
            api_expected_copies[24] = direction ? api_expected_copy{28, 0, 2} : api_expected_copy{0, 28, 2};
            assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
            shared_bytes = static_cast<unsigned char *>(mapped);
            std::memcpy(shared_bytes + 4096, "0123456789abcdefghijklmnopqrstuv", 32);
            unmap_memory(device, source_image_memory);
            assert(begin(command, &begin_info) == VK_SUCCESS);
            if (!direction && !alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(command, &shared_upload);
            if (!direction && alias) osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(command, &shared_upload);
            if (direction && !alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(command, &shared_download);
            if (direction && alias) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(command, &shared_download);
            assert(end(command) == VK_SUCCESS);
            simulate_ranged_copy = true;
            assert(submit(queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS && api_expected_copy_index == 25);
            simulate_ranged_copy = false;
            assert(map_memory(device, source_image_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
            shared_bytes = static_cast<unsigned char *>(mapped);
            for (unsigned i = 0; i < 32; ++i) {
                unsigned char expected = static_cast<unsigned char>("0123456789abcdefghijklmnopqrstuv"[i]);
                if (!direction) {
                    if (i >= 12 && i < 14) expected = static_cast<unsigned char>("0123456789abcdefghijklmnopqrstuv"[8 + i - 12]);
                    if (i >= 16 && i < 18) expected = static_cast<unsigned char>("0123456789abcdefghijklmnopqrstuv"[20 + i - 16]);
                    if (i >= 28 && i < 30) expected = static_cast<unsigned char>("0123456789abcdefghijklmnopqrstuv"[i - 28]);
                } else {
                    if (i >= 8 && i < 10) expected = static_cast<unsigned char>("0123456789abcdefghijklmnopqrstuv"[12 + i - 8]);
                    if (i >= 20 && i < 22) expected = static_cast<unsigned char>("0123456789abcdefghijklmnopqrstuv"[16 + i - 20]);
                    if (i < 2) expected = static_cast<unsigned char>("0123456789abcdefghijklmnopqrstuv"[28 + i]);
                }
                assert(shared_bytes[4096 + i] == expected);
            }
            for (unsigned i = 32; i < 4096; ++i) assert(shared_bytes[i] == 0xcc);
            for (unsigned i = 4128; i < 8192; ++i) assert(shared_bytes[i] == 0xcc);
            unmap_memory(device, source_image_memory);
            assert(reset(command, 0) == VK_SUCCESS);
        }
    }
    api_expected_copy_index = saved_copy_index;
    api_expected_copy_count = saved_copy_count;
    std::memcpy(api_expected_copies, saved_copies, sizeof(saved_copies));
    simulate_ranged_copy = saved_simulate_ranged_copy;
    std::puts("PASS buffer/image copy2 shared backing: padded rows overlap rejection and disjoint byte guards");
    destroy_buffer(device, shared_buffer, nullptr);
    destroy_image(device, shared_image, nullptr);

    destroy_image(device, source_image, &image_allocator);
    destroy_image(device, destination_image, &image_allocator);
    destroy_buffer(device, source_buffer, nullptr);
    destroy_buffer(device, destination_buffer, nullptr);
    free_memory(device, source_buffer_memory, nullptr);
    free_memory(device, destination_buffer_memory, nullptr);
    free_memory(device, source_image_memory, nullptr);
    free_memory(device, undersized_image_memory, nullptr);
    free_memory(device, destination_image_memory, nullptr);
    free_commands(device, pool, 1, &command);
    destroy_pool(device, pool, &image_allocator);
    destroy_device_api(device, nullptr); // also retires the still-live 1D image and memory
    assert(api_expected_copy_index == 20 && image_allocator_state.allocated ==
        image_allocator_state.freed + 26); // includes six injected blit adapter failures
    std::puts("PASS public vkDestroyImageView: creation allocator pairing and device teardown");
    for (UINT i = 0; i < api_resource_count; ++i) assert(!api_resources[i].live);
    buffer_api_mode = false;
    simulate_ranged_copy = false;
    std::puts("PASS public Vulkan linear R8 images: exact row-pitched buffer/image/image copies, image barriers/layouts, same-image disjoint staging, 1D/2D queries and guards");
}

struct debug_utils_callback_capture {
    uint32_t count;
    VkDebugUtilsMessageSeverityFlagBitsEXT severity;
    VkDebugUtilsMessageTypeFlagsEXT types;
    const VkDebugUtilsMessengerCallbackDataEXT *data;
    const VkDebugUtilsMessengerCallbackDataEXT *expected_data;
    int *order;
    int last_order;
};

static VKAPI_ATTR VkBool32 VKAPI_CALL capture_debug_utils_message(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT *data, void *user_data)
{
    auto *capture = static_cast<debug_utils_callback_capture *>(user_data);
    assert(capture && data && data->sType ==
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT);
    if (capture->expected_data) assert(data == capture->expected_data);
    ++capture->count;
    capture->severity = severity;
    capture->types = types;
    capture->data = data;
    if (capture->order) capture->last_order = ++*capture->order;
    return VK_FALSE;
}

struct debug_utils_concurrent_capture {
    volatile LONG calls;
    volatile LONG active_callbacks;
    volatile LONG peak_active_callbacks;
    volatile LONG first_callbacks;
    volatile LONG rendezvous_failures;
    HANDLE rendezvous;
};
struct debug_utils_submit_thread_args {
    VkInstance instance;
    const VkDebugUtilsMessengerCallbackDataEXT *data;
    uint32_t iterations;
};
static VKAPI_ATTR VkBool32 VKAPI_CALL capture_concurrent_debug_utils_message(
    VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT *, void *user_data)
{
    auto *capture = static_cast<debug_utils_concurrent_capture *>(user_data);
    static thread_local bool first_callback_on_thread = true;
    const LONG active = InterlockedIncrement(&capture->active_callbacks);
    LONG peak = InterlockedCompareExchange(&capture->peak_active_callbacks, 0, 0);
    while (active > peak) {
        const LONG previous = InterlockedCompareExchange(
            &capture->peak_active_callbacks, active, peak);
        if (previous == peak) break;
        peak = previous;
    }
    if (first_callback_on_thread) {
        first_callback_on_thread = false;
        if (InterlockedIncrement(&capture->first_callbacks) == 2) {
            if (!SetEvent(capture->rendezvous))
                InterlockedIncrement(&capture->rendezvous_failures);
        } else if (WaitForSingleObject(capture->rendezvous, 5000) != WAIT_OBJECT_0) {
            InterlockedIncrement(&capture->rendezvous_failures);
        }
    }
    InterlockedIncrement(&capture->calls);
    InterlockedDecrement(&capture->active_callbacks);
    return VK_FALSE;
}
static DWORD WINAPI submit_debug_utils_messages_from_thread(void *context)
{
    auto *args = static_cast<debug_utils_submit_thread_args *>(context);
    for (uint32_t i = 0; i < args->iterations; ++i)
        osvgpu_vulkan_fixture_submit_debug_utils_message(args->instance,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, args->data);
    return 0;
}

struct debug_report_capture {
    unsigned calls;
    VkDebugReportFlagsEXT flags;
    VkDebugReportObjectTypeEXT object_type;
    uint64_t object;
    size_t location;
    int32_t message_code;
    const char *layer_prefix;
    const char *message;
};
static VKAPI_ATTR VkBool32 VKAPI_CALL capture_debug_report(VkDebugReportFlagsEXT flags,
    VkDebugReportObjectTypeEXT object_type, uint64_t object, size_t location,
    int32_t message_code, const char *layer_prefix, const char *message, void *user)
{
    auto &capture = *static_cast<debug_report_capture *>(user);
    ++capture.calls;
    capture.flags = flags;
    capture.object_type = object_type;
    capture.object = object;
    capture.location = location;
    capture.message_code = message_code;
    capture.layer_prefix = layer_prefix;
    capture.message = message;
    return VK_FALSE;
}
struct debug_report_overlap {
    HANDLE rendezvous;
    volatile LONG entered;
    volatile LONG failures;
    DWORD submit_threads[2];
    DWORD callback_threads[2];
};
struct debug_report_submit {
    VkInstance instance;
    PFN_vkDebugReportMessageEXT message;
    debug_report_overlap *overlap;
    unsigned slot;
};
static VKAPI_ATTR VkBool32 VKAPI_CALL overlap_debug_report(VkDebugReportFlagsEXT,
    VkDebugReportObjectTypeEXT, uint64_t, size_t, int32_t, const char *, const char *,
    void *user)
{
    auto &overlap = *static_cast<debug_report_overlap *>(user);
    const LONG entered = InterlockedIncrement(&overlap.entered);
    if (entered > 0 && entered <= 2)
        overlap.callback_threads[entered - 1] = GetCurrentThreadId();
    if (entered == 2) SetEvent(overlap.rendezvous);
    if (WaitForSingleObject(overlap.rendezvous, 2000) != WAIT_OBJECT_0)
        InterlockedIncrement(&overlap.failures);
    return VK_FALSE;
}
static DWORD WINAPI submit_debug_report(void *context)
{
    auto &submit = *static_cast<debug_report_submit *>(context);
    submit.overlap->submit_threads[submit.slot] = GetCurrentThreadId();
    submit.message(submit.instance, VK_DEBUG_REPORT_WARNING_BIT_EXT,
        VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT, 0, 0, 0, "concurrency", "overlap");
    return 0;
}

extern "C" void osvgpu_vulkan_fixture_debug_report(VkInstance, VkDebugReportFlagsEXT,
    VkDebugReportObjectTypeEXT, uint64_t, size_t, int32_t, const char *, const char *);

static void test_debug_report_discovery_fixture(PFN_vkGetInstanceProcAddr gipa,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *))
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    const char *extensions[] = {VK_EXT_DEBUG_REPORT_EXTENSION_NAME};
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = extensions;
    VkInstance instance{};
    assert(create && create(&info, nullptr, &instance) == VK_SUCCESS && instance);
    set_backend(instance, &fixture_discovery_backend);
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(instance, "vkEnumeratePhysicalDevices"));
    assert(enumerate);
    const uint32_t probes_before = fixture_discovery_probe_calls;
    uint32_t discovered = 0;
    assert(enumerate(instance, &discovered, nullptr) == VK_SUCCESS);
    assert(fixture_discovery_probe_calls > probes_before);

    const auto create_callback = reinterpret_cast<PFN_vkCreateDebugReportCallbackEXT>(
        gipa(instance, "vkCreateDebugReportCallbackEXT"));
    const auto destroy_callback = reinterpret_cast<PFN_vkDestroyDebugReportCallbackEXT>(
        gipa(instance, "vkDestroyDebugReportCallbackEXT"));
    const auto submit = reinterpret_cast<PFN_vkDebugReportMessageEXT>(
        gipa(instance, "vkDebugReportMessageEXT"));
    const auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(instance, "vkDestroyInstance"));
    assert(create_callback && destroy_callback && submit && destroy_instance);
    debug_report_capture capture{};
    VkDebugReportCallbackCreateInfoEXT callback_info{};
    callback_info.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT;
    callback_info.flags = VK_DEBUG_REPORT_WARNING_BIT_EXT;
    callback_info.pfnCallback = capture_debug_report;
    callback_info.pUserData = &capture;
    VkDebugReportCallbackEXT callback{};
    assert(create_callback(instance, &callback_info, nullptr, &callback) == VK_SUCCESS && callback);
    submit(instance, VK_DEBUG_REPORT_WARNING_BIT_EXT,
        VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT, 0x43, 9, 10, "discovery", "combined fixture");
    assert(capture.calls == 1 && capture.flags == VK_DEBUG_REPORT_WARNING_BIT_EXT &&
        capture.object_type == VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT &&
        capture.object == 0x43 && capture.location == 9 && capture.message_code == 10 &&
        std::strcmp(capture.layer_prefix, "discovery") == 0 &&
        std::strcmp(capture.message, "combined fixture") == 0);
    osvgpu_vulkan_fixture_debug_report(instance, VK_DEBUG_REPORT_WARNING_BIT_EXT,
        VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT, 0x44, 11, 12,
        "discovery", "driver-origin");
    assert(capture.calls == 2 && capture.object == 0x44 && capture.location == 11 &&
        capture.message_code == 12 && std::strcmp(capture.message, "driver-origin") == 0);
    destroy_callback(instance, callback, nullptr);

    debug_report_overlap overlap{};
    overlap.rendezvous = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(overlap.rendezvous);
    callback_info.pfnCallback = overlap_debug_report;
    callback_info.pUserData = &overlap;
    assert(create_callback(instance, &callback_info, nullptr, &callback) == VK_SUCCESS && callback);
    debug_report_submit submits[2]{{instance, submit, &overlap, 0},
        {instance, submit, &overlap, 1}};
    HANDLE submit_threads[2]{
        CreateThread(nullptr, 0, submit_debug_report, &submits[0], 0, nullptr),
        CreateThread(nullptr, 0, submit_debug_report, &submits[1], 0, nullptr)};
    assert(submit_threads[0] && submit_threads[1]);
    assert(WaitForMultipleObjects(2, submit_threads, TRUE, 5000) == WAIT_OBJECT_0);
    const bool callbacks_match_submit_threads =
        (overlap.callback_threads[0] == overlap.submit_threads[0] &&
         overlap.callback_threads[1] == overlap.submit_threads[1]) ||
        (overlap.callback_threads[0] == overlap.submit_threads[1] &&
         overlap.callback_threads[1] == overlap.submit_threads[0]);
    assert(InterlockedCompareExchange(&overlap.entered, 0, 0) == 2 &&
        InterlockedCompareExchange(&overlap.failures, 0, 0) == 0 &&
        callbacks_match_submit_threads);
    CloseHandle(submit_threads[0]);
    CloseHandle(submit_threads[1]);
    destroy_callback(instance, callback, nullptr);
    CloseHandle(overlap.rendezvous);
    std::puts("PASS WDDM debug-report overlap: two Windows submit threads, callback thread attribution, bounded rendezvous");
    destroy_instance(instance, nullptr);
    std::puts("PASS combined discovery/debug-report fixture: probe dispatch, API submit and ICD-origin payload");
}

static void test_debug_utils_lifecycle(PFN_vkGetInstanceProcAddr gipa)
{
    assert(gipa);
    const auto create_instance_api = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    assert(create_instance_api);

    const char *mixed_extensions[] = {
        VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_DEBUG_REPORT_EXTENSION_NAME};
    VkDebugReportCallbackCreateInfoEXT mixed_report{};
    mixed_report.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT;
    mixed_report.flags = VK_DEBUG_REPORT_INFORMATION_BIT_EXT;
    debug_report_capture report_before_utils{};
    mixed_report.pfnCallback = capture_debug_report;
    mixed_report.pUserData = &report_before_utils;
    VkDebugUtilsMessengerCreateInfoEXT mixed_utils{};
    mixed_utils.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    mixed_utils.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
    mixed_utils.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
    debug_utils_callback_capture utils_after_report{};
    mixed_utils.pfnUserCallback = capture_debug_utils_message;
    mixed_utils.pUserData = &utils_after_report;
    VkInstanceCreateInfo mixed_info{};
    mixed_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    mixed_info.enabledExtensionCount = 2;
    mixed_info.ppEnabledExtensionNames = mixed_extensions;
    VkInstance mixed_instance{};
    mixed_info.pNext = &mixed_report;
    mixed_report.pNext = &mixed_utils;
    assert(create_debug_utils_instance(&mixed_info, nullptr,
        &mixed_instance) == VK_SUCCESS && mixed_instance);
    assert(report_before_utils.calls == 1 && utils_after_report.count == 1);
    auto destroy_mixed = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(mixed_instance, "vkDestroyInstance"));
    assert(destroy_mixed);
    destroy_mixed(mixed_instance, nullptr);
    assert(report_before_utils.calls == 2 && utils_after_report.count == 2);

    debug_report_capture report_after_utils{};
    mixed_report.pUserData = &report_after_utils;
    debug_utils_callback_capture utils_before_report{};
    mixed_utils.pUserData = &utils_before_report;
    mixed_utils.pNext = &mixed_report;
    mixed_report.pNext = nullptr;
    mixed_info.pNext = &mixed_utils;
    mixed_instance = VK_NULL_HANDLE;
    assert(create_debug_utils_instance(&mixed_info, nullptr,
        &mixed_instance) == VK_SUCCESS && mixed_instance);
    assert(report_after_utils.calls == 1 && utils_before_report.count == 1);
    destroy_mixed = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(mixed_instance, "vkDestroyInstance"));
    assert(destroy_mixed);
    destroy_mixed(mixed_instance, nullptr);
    assert(report_after_utils.calls == 2 && utils_before_report.count == 2);
    std::puts("PASS WDDM mixed debug-report/debug-utils pNext orders: creation and destruction callbacks");

    int lifecycle_order = 0;
    debug_utils_callback_capture lifecycle_a{}, lifecycle_b{};
    lifecycle_a.order = &lifecycle_order;
    lifecycle_b.order = &lifecycle_order;
    VkDebugUtilsMessengerCreateInfoEXT callback_a{};
    callback_a.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    callback_a.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    callback_a.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
    callback_a.pfnUserCallback = capture_debug_utils_message;
    callback_a.pUserData = &lifecycle_a;
    VkDebugUtilsMessengerCreateInfoEXT callback_b{};
    callback_b.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    callback_b.pNext = nullptr;
    callback_b.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
    callback_b.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    callback_b.pfnUserCallback = capture_debug_utils_message;
    callback_b.pUserData = &lifecycle_b;
    callback_a.pNext = &callback_b;
    const char *extensions[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pNext = &callback_a;
    instance_info.enabledExtensionCount = 1;
    instance_info.ppEnabledExtensionNames = extensions;
    VkInstance instance{};
    assert(create_debug_utils_instance(&instance_info, nullptr,
        &instance) == VK_SUCCESS && instance);
    assert(lifecycle_a.count == 1 && lifecycle_b.count == 1 &&
        lifecycle_a.last_order == 1 && lifecycle_b.last_order == 2);
    const auto destroy_instance_api = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(instance, "vkDestroyInstance"));
    assert(destroy_instance_api);

    const auto enumerate_extensions = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    assert(enumerate_extensions);
    uint32_t extension_count = 0;
    assert(enumerate_extensions(nullptr, &extension_count, nullptr) == VK_SUCCESS);
    VkExtensionProperties extension_properties[16]{};
    assert(extension_count <= 16);
    uint32_t extension_capacity = 16;
    assert(enumerate_extensions(nullptr, &extension_capacity, extension_properties) == VK_SUCCESS);
    uint32_t debug_utils_advertised = 0;
    for (uint32_t i = 0; i < extension_capacity; ++i)
        debug_utils_advertised += !std::strcmp(extension_properties[i].extensionName,
            VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    assert(debug_utils_advertised == 1);
    assert(gipa(instance, "vkCreateDebugUtilsMessengerEXT") &&
        gipa(instance, "vkDestroyDebugUtilsMessengerEXT") &&
        gipa(instance, "vkSubmitDebugUtilsMessageEXT"));

    device_allocator_state owner_allocator_state{}, compatible_allocator_state{};
    VkAllocationCallbacks owner_allocator{};
    owner_allocator.pUserData = &owner_allocator_state;
    owner_allocator.pfnAllocation = device_allocate;
    owner_allocator.pfnReallocation = device_reallocate;
    owner_allocator.pfnFree = device_free;
    VkAllocationCallbacks compatible_allocator{};
    compatible_allocator.pUserData = &compatible_allocator_state;
    compatible_allocator.pfnAllocation = compatible_device_allocate;
    compatible_allocator.pfnReallocation = compatible_device_reallocate;
    compatible_allocator.pfnFree = compatible_device_free;

    VkDebugUtilsMessengerCreateInfoEXT messenger_info_a{};
    messenger_info_a.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    messenger_info_a.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    messenger_info_a.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    debug_utils_callback_capture messenger_capture_a{};
    messenger_info_a.pfnUserCallback = capture_debug_utils_message;
    messenger_info_a.pUserData = &messenger_capture_a;
    VkDebugUtilsMessengerCreateInfoEXT messenger_info_b{};
    messenger_info_b.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    messenger_info_b.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger_info_b.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debug_utils_callback_capture messenger_capture_b{};
    messenger_info_b.pfnUserCallback = capture_debug_utils_message;
    messenger_info_b.pUserData = &messenger_capture_b;
    VkDebugUtilsMessengerEXT messenger_a{}, messenger_b{};
    VkDebugUtilsMessengerCreateInfoEXT invalid_messenger_info = messenger_info_a;
    invalid_messenger_info.messageType = 0;
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance,
        &invalid_messenger_info, &owner_allocator, &messenger_a) ==
        VK_ERROR_INITIALIZATION_FAILED && !messenger_a);
    invalid_messenger_info = messenger_info_a;
    invalid_messenger_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance,
        &invalid_messenger_info, &owner_allocator, &messenger_a) ==
        VK_ERROR_INITIALIZATION_FAILED && !messenger_a);
    VkAllocationCallbacks invalid_allocator = owner_allocator;
    invalid_allocator.pfnReallocation = nullptr;
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance, &messenger_info_a,
        &invalid_allocator, &messenger_a) == VK_ERROR_INITIALIZATION_FAILED && !messenger_a);
    assert(owner_allocator_state.allocated == 0);
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance, &messenger_info_a,
        &owner_allocator, &messenger_a) == VK_SUCCESS && messenger_a);
    assert(owner_allocator_state.allocated == 1);
    device_allocation_fail_countdown = 0;
    VkDebugUtilsMessengerEXT oom_messenger{};
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance, &messenger_info_b,
        &owner_allocator, &oom_messenger) == VK_ERROR_OUT_OF_HOST_MEMORY && !oom_messenger);
    device_allocation_fail_countdown = -1;
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance, &messenger_info_b,
        &owner_allocator, &messenger_b) == VK_SUCCESS && messenger_b);
    assert(owner_allocator_state.allocated == 3 && owner_allocator_state.freed == 0);

    VkDebugUtilsMessengerCallbackDataEXT message_data{};
    message_data.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT;
    message_data.pMessageIdName = "OSVGPU-TEST-CALLBACK-PAYLOAD";
    message_data.messageIdNumber = 73;
    message_data.pMessage = "preserve callback data and pointed-to payload";
    VkDebugUtilsLabelEXT queue_label{};
    queue_label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    queue_label.pLabelName = "queue-label";
    queue_label.color[0] = 0.25f;
    queue_label.color[3] = 1.0f;
    VkDebugUtilsLabelEXT command_label{};
    command_label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    command_label.pLabelName = "command-label";
    VkDebugUtilsObjectNameInfoEXT object_info{};
    object_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    object_info.objectType = VK_OBJECT_TYPE_BUFFER;
    object_info.objectHandle = 0x1234;
    object_info.pObjectName = "payload-buffer";
    message_data.queueLabelCount = 1;
    message_data.pQueueLabels = &queue_label;
    message_data.cmdBufLabelCount = 1;
    message_data.pCmdBufLabels = &command_label;
    message_data.objectCount = 1;
    message_data.pObjects = &object_info;
    messenger_capture_a.expected_data = &message_data;
    messenger_capture_b.expected_data = &message_data;
    auto check_payload = [&message_data, &queue_label, &command_label, &object_info](
        const debug_utils_callback_capture &capture,
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT types) {
        assert(capture.data == &message_data && capture.severity == severity &&
            capture.types == types && capture.data->pMessageIdName ==
                message_data.pMessageIdName && capture.data->pMessage == message_data.pMessage &&
            capture.data->messageIdNumber == message_data.messageIdNumber &&
            capture.data->pQueueLabels == message_data.pQueueLabels &&
            capture.data->pCmdBufLabels == message_data.pCmdBufLabels &&
            capture.data->pObjects == message_data.pObjects &&
            capture.data->pQueueLabels[0].pLabelName == queue_label.pLabelName &&
            capture.data->pCmdBufLabels[0].pLabelName == command_label.pLabelName &&
            capture.data->pObjects[0].pObjectName == object_info.pObjectName &&
            capture.data->pObjects[0].objectHandle == object_info.objectHandle);
    };
    osvgpu_vulkan_fixture_submit_debug_utils_message(instance,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &message_data);
    assert(messenger_capture_a.count == 1 && messenger_capture_b.count == 0);
    check_payload(messenger_capture_a, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT);
    osvgpu_vulkan_fixture_submit_debug_utils_message(instance,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, &message_data);
    assert(messenger_capture_a.count == 2 && messenger_capture_b.count == 1);
    check_payload(messenger_capture_a, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT);
    check_payload(messenger_capture_b, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT);
    osvgpu_vulkan_fixture_submit_debug_utils_message(instance,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT, &message_data);
    assert(messenger_capture_a.count == 2 && messenger_capture_b.count == 2);
    check_payload(messenger_capture_b, VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT);
    assert(lifecycle_a.count == 1 && lifecycle_b.count == 1);

    VkInstance other_instance{};
    VkInstanceCreateInfo other_info{};
    other_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    other_info.enabledExtensionCount = 1;
    other_info.ppEnabledExtensionNames = extensions;
    assert(create_debug_utils_instance(&other_info, nullptr,
        &other_instance) == VK_SUCCESS);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(other_instance, messenger_a,
        &compatible_allocator);
    assert(owner_allocator_state.freed == 0);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(instance, messenger_a, nullptr);
    assert(owner_allocator_state.freed == 0);
    osvgpu_vulkan_fixture_submit_debug_utils_message(instance,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &message_data);
    assert(messenger_capture_a.count == 3);
    check_payload(messenger_capture_a, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(instance, messenger_a,
        &compatible_allocator);
    assert(owner_allocator_state.freed == 1 && compatible_allocator_state.freed == 0);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(instance, messenger_b,
        &owner_allocator);
    assert(owner_allocator_state.freed == 2);

    VkDebugUtilsMessengerEXT default_messenger{};
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance, &messenger_info_a,
        nullptr, &default_messenger) == VK_SUCCESS && default_messenger);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(instance, default_messenger,
        &compatible_allocator);
    osvgpu_vulkan_fixture_submit_debug_utils_message(instance,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &message_data);
    assert(messenger_capture_a.count == 4);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(instance, default_messenger, nullptr);

    debug_utils_concurrent_capture concurrent_capture{};
    VkDebugUtilsMessengerCreateInfoEXT concurrent_info{};
    concurrent_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    concurrent_info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
    concurrent_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
    concurrent_info.pfnUserCallback = capture_concurrent_debug_utils_message;
    concurrent_info.pUserData = &concurrent_capture;
    concurrent_capture.rendezvous = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(concurrent_capture.rendezvous);
    VkDebugUtilsMessengerEXT concurrent_messenger{};
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(instance, &concurrent_info,
        nullptr, &concurrent_messenger) == VK_SUCCESS && concurrent_messenger);
    debug_utils_submit_thread_args submit_args{instance, &message_data, 1000};
    HANDLE submit_threads[2] = {
        CreateThread(nullptr, 0, submit_debug_utils_messages_from_thread, &submit_args, 0,
            nullptr),
        CreateThread(nullptr, 0, submit_debug_utils_messages_from_thread, &submit_args, 0,
            nullptr)};
    assert(submit_threads[0] && submit_threads[1]);
    assert(WaitForMultipleObjects(2, submit_threads, TRUE, 10000) == WAIT_OBJECT_0);
    CloseHandle(submit_threads[0]);
    CloseHandle(submit_threads[1]);
    std::printf("debug-utils concurrent callbacks=%ld peak=%ld rendezvous_failures=%ld\n",
        concurrent_capture.calls, concurrent_capture.peak_active_callbacks,
        concurrent_capture.rendezvous_failures);
    assert(concurrent_capture.calls == 2000 &&
        concurrent_capture.peak_active_callbacks == 2 &&
        concurrent_capture.first_callbacks == 2 &&
        concurrent_capture.rendezvous_failures == 0);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(instance, concurrent_messenger,
        nullptr);
    assert(CloseHandle(concurrent_capture.rendezvous));
    std::puts("PASS debug-utils concurrent callback overlap: peak active callbacks=2; 2 threads x 1000 submissions");

    reinterpret_cast<PFN_vkDestroyInstance>(gipa(other_instance, "vkDestroyInstance"))(
        other_instance, nullptr);

    device_allocator_state inherited_allocator_state{};
    VkAllocationCallbacks inherited_allocator{};
    inherited_allocator.pUserData = &inherited_allocator_state;
    inherited_allocator.pfnAllocation = device_allocate;
    inherited_allocator.pfnReallocation = device_reallocate;
    inherited_allocator.pfnFree = device_free;
    VkInstance inherited_instance{};
    assert(create_debug_utils_instance(&other_info,
        &inherited_allocator, &inherited_instance) == VK_SUCCESS && inherited_instance);
    const auto destroy_inherited_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(inherited_instance, "vkDestroyInstance"));
    assert(destroy_inherited_instance);
    assert(inherited_allocator_state.allocated == 1);
    device_allocation_fail_countdown = 0;
    VkDebugUtilsMessengerEXT inherited_oom{};
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(inherited_instance,
        &messenger_info_a, nullptr, &inherited_oom) == VK_ERROR_OUT_OF_HOST_MEMORY &&
        !inherited_oom && inherited_allocator_state.allocated == 2 &&
        inherited_allocator_state.freed == 0);
    device_allocation_fail_countdown = -1;
    VkDebugUtilsMessengerEXT inherited_messenger{};
    assert(osvgpu_vulkan_fixture_create_debug_utils_messenger(inherited_instance,
        &messenger_info_a, nullptr, &inherited_messenger) == VK_SUCCESS &&
        inherited_messenger && inherited_allocator_state.allocated == 3);
    osvgpu_vulkan_fixture_destroy_debug_utils_messenger(inherited_instance,
        inherited_messenger, nullptr);
    assert(inherited_allocator_state.freed == 1);
    destroy_inherited_instance(inherited_instance, nullptr);
    assert(inherited_allocator_state.freed == 2);

    lifecycle_order = 0;
    destroy_instance_api(instance, nullptr);
    assert(lifecycle_a.count == 2 && lifecycle_b.count == 2 &&
        lifecycle_a.last_order == 1 && lifecycle_b.last_order == 2);
    std::puts("PASS VK_EXT_debug_utils gated fixture: two pNext lifecycle callbacks, scope filters, payload preservation, owner checks, OOM, compatible allocators and cleanup");
}

struct debug_utils_metadata_allocator_state { uint32_t allocated, freed; bool fail_next; };
static VKAPI_ATTR void *VKAPI_CALL debug_utils_metadata_allocate(void *context,
    size_t bytes, size_t alignment, VkSystemAllocationScope)
{
    auto &state = *static_cast<debug_utils_metadata_allocator_state *>(context);
    assert(alignment <= alignof(void *));
    if (state.fail_next) { state.fail_next = false; return nullptr; }
    ++state.allocated;
    return std::malloc(bytes);
}
static VKAPI_ATTR void *VKAPI_CALL debug_utils_metadata_reallocate(void *context,
    void *original, size_t bytes, size_t alignment, VkSystemAllocationScope)
{
    assert(alignment <= alignof(void *));
    if (!original) return debug_utils_metadata_allocate(context, bytes, alignment,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!bytes) { std::free(original); return nullptr; }
    return std::realloc(original, bytes);
}
static VKAPI_ATTR void VKAPI_CALL debug_utils_metadata_free(void *context, void *memory)
{
    if (!memory) return;
    ++static_cast<debug_utils_metadata_allocator_state *>(context)->freed;
    std::free(memory);
}

static void test_debug_utils_object_metadata(PFN_vkGetInstanceProcAddr gipa,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *))
{
    const char *extensions[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.enabledExtensionCount = 1;
    instance_info.ppEnabledExtensionNames = extensions;
    VkInstance instance{};
    assert(create_debug_utils_instance(&instance_info, nullptr,
        &instance) == VK_SUCCESS && instance);
    set_backend(instance, &fixture_discovery_backend);
    const auto adapter_devices = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
        gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    const auto create_device = reinterpret_cast<PFN_vkCreateDevice>(
        gipa(instance, "vkCreateDevice"));
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    assert(adapter_devices && create_device && gdpa);
    uint32_t physical_count = 1;
    VkPhysicalDevice physical{};
    assert(adapter_devices(instance, luid, &physical_count, &physical) == VK_SUCCESS &&
        physical_count == 1 && physical);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    debug_utils_metadata_allocator_state allocations{};
    VkAllocationCallbacks callbacks{};
    callbacks.pUserData = &allocations;
    callbacks.pfnAllocation = debug_utils_metadata_allocate;
    callbacks.pfnReallocation = debug_utils_metadata_reallocate;
    callbacks.pfnFree = debug_utils_metadata_free;
    VkDevice device{};
    assert(create_device(physical, &device_info, &callbacks, &device) == VK_SUCCESS && device);
    assert(gipa(instance, "vkSetDebugUtilsObjectNameEXT") &&
        gipa(instance, "vkSetDebugUtilsObjectTagEXT") &&
        gdpa(device, "vkSetDebugUtilsObjectNameEXT") &&
        gdpa(device, "vkSetDebugUtilsObjectTagEXT"));
    const auto destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(
        gdpa(device, "vkDestroyDevice"));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(
        gdpa(device, "vkGetDeviceQueue"));
    const auto create_event = reinterpret_cast<PFN_vkCreateEvent>(
        gdpa(device, "vkCreateEvent"));
    const auto destroy_event = reinterpret_cast<PFN_vkDestroyEvent>(
        gdpa(device, "vkDestroyEvent"));
    const auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(instance, "vkDestroyInstance"));
    assert(destroy_device && get_queue && create_event && destroy_event && destroy_instance);
    VkQueue queue{};
    get_queue(device, 0, 0, &queue);
    assert(queue);
    VkEventCreateInfo event_info{};
    event_info.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    VkEvent event{};
    assert(create_event(device, &event_info, nullptr, &event) == VK_SUCCESS && event);

    const uint64_t device_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device));
    VkDebugUtilsObjectNameInfoEXT name{};
    name.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    name.objectType = VK_OBJECT_TYPE_DEVICE;
    name.objectHandle = device_key;
    char original_name[] = "device-original";
    name.pObjectName = original_name;
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);
    std::strcpy(original_name, "mutated-input");
    char name_out[64]{};
    size_t name_size = sizeof(name_out);
    assert(osvgpu_vulkan_fixture_copy_debug_utils_object_name(device,
        VK_OBJECT_TYPE_DEVICE, device_key, name_out, &name_size) &&
        std::strcmp(name_out, "device-original") == 0);
    name.pObjectName = "device-replacement";
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);
    allocations.fail_next = true;
    name.pObjectName = "oom-replacement";
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    name_size = sizeof(name_out);
    assert(osvgpu_vulkan_fixture_copy_debug_utils_object_name(device,
        VK_OBJECT_TYPE_DEVICE, device_key, name_out, &name_size) &&
        std::strcmp(name_out, "device-replacement") == 0);
    name.pObjectName = "";
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);
    name_size = sizeof(name_out);
    assert(!osvgpu_vulkan_fixture_copy_debug_utils_object_name(device,
        VK_OBJECT_TYPE_DEVICE, device_key, name_out, &name_size));
    name.pObjectName = "remove-by-null";
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);
    name.pObjectName = nullptr;
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);

    const uint64_t event_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(event));
    name.objectType = VK_OBJECT_TYPE_EVENT;
    name.objectHandle = event_key;
    name.pObjectName = "event-lifetime";
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);
    name.objectHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(queue));
    name.objectType = VK_OBJECT_TYPE_QUEUE;
    name.pObjectName = "owned-queue";
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);
    name.objectType = VK_OBJECT_TYPE_EVENT;
    name.objectHandle = event_key;
    name.pObjectName = "wrong-owner";
    VkDevice other_device{};
    assert(create_device(physical, &device_info, nullptr, &other_device) == VK_SUCCESS && other_device);
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(other_device, &name) ==
        VK_ERROR_VALIDATION_FAILED_EXT);
    reinterpret_cast<PFN_vkDestroyDevice>(gdpa(other_device, "vkDestroyDevice"))(
        other_device, nullptr);

    const unsigned char tag_bytes[] = {0, 0x7f, 0x80, 0xff, 0x41};
    unsigned char tag_input[sizeof(tag_bytes)];
    std::memcpy(tag_input, tag_bytes, sizeof(tag_bytes));
    VkDebugUtilsObjectTagInfoEXT tag{};
    tag.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_TAG_INFO_EXT;
    tag.objectType = VK_OBJECT_TYPE_DEVICE;
    tag.objectHandle = device_key;
    tag.tagName = UINT64_C(0x123456789abcdef0);
    tag.tagSize = sizeof(tag_input);
    tag.pTag = tag_input;
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_tag(device, &tag) == VK_SUCCESS);
    std::memset(tag_input, 0x55, sizeof(tag_input));
    unsigned char tag_out[sizeof(tag_bytes)]{};
    size_t tag_size = sizeof(tag_out);
    assert(osvgpu_vulkan_fixture_copy_debug_utils_object_tag(device,
        VK_OBJECT_TYPE_DEVICE, device_key, tag.tagName, tag_out, &tag_size) &&
        tag_size == sizeof(tag_bytes) && !std::memcmp(tag_out, tag_bytes, sizeof(tag_bytes)));
    const unsigned char replacement_tag[] = {9, 8, 7};
    tag.pTag = replacement_tag;
    tag.tagSize = sizeof(replacement_tag);
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_tag(device, &tag) == VK_SUCCESS);
    unsigned char replacement_out[sizeof(replacement_tag)]{};
    tag_size = sizeof(replacement_out);
    assert(osvgpu_vulkan_fixture_copy_debug_utils_object_tag(device,
        VK_OBJECT_TYPE_DEVICE, device_key, tag.tagName, replacement_out, &tag_size) &&
        tag_size == sizeof(replacement_tag) &&
        !std::memcmp(replacement_out, replacement_tag, sizeof(replacement_tag)));
    const unsigned char failed_tag[] = {1, 2, 3, 4};
    tag.pTag = failed_tag;
    tag.tagSize = sizeof(failed_tag);
    allocations.fail_next = true;
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_tag(device, &tag) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    tag_size = sizeof(tag_out);
    assert(osvgpu_vulkan_fixture_copy_debug_utils_object_tag(device,
        VK_OBJECT_TYPE_DEVICE, device_key, tag.tagName, tag_out, &tag_size) &&
        tag_size == sizeof(replacement_tag) &&
        !std::memcmp(tag_out, replacement_tag, sizeof(replacement_tag)));
    tag.tagSize = 0;
    tag.pTag = nullptr;
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_tag(device, &tag) == VK_SUCCESS);
    tag_size = sizeof(tag_out);
    assert(!osvgpu_vulkan_fixture_copy_debug_utils_object_tag(device,
        VK_OBJECT_TYPE_DEVICE, device_key, tag.tagName, tag_out, &tag_size));

    const auto create_sampler = reinterpret_cast<PFN_vkCreateSampler>(gdpa(device, "vkCreateSampler"));
    const auto destroy_sampler = reinterpret_cast<PFN_vkDestroySampler>(gdpa(device, "vkDestroySampler"));
    assert(create_sampler && destroy_sampler);
    VkSamplerCreateInfo sampler_info{};
    sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    VkSampler sampler{};
    assert(create_sampler(device, &sampler_info, nullptr, &sampler) == VK_SUCCESS);
    std::array<unsigned char, 64> descriptor_bytes{};
    descriptor_bytes.fill(0xa5);
    const size_t sampler_descriptor_size = osvgpu_vulkan_fixture_sampler_descriptor_size();
    assert(sampler_descriptor_size > 0 && sampler_descriptor_size <= descriptor_bytes.size());
    assert(!osvgpu_vulkan_fixture_encode_sampler_descriptor(device, sampler,
        descriptor_bytes.data(), sampler_descriptor_size - 1));
    for (const auto byte : descriptor_bytes) assert(byte == 0xa5);
    assert(!osvgpu_vulkan_fixture_encode_sampler_descriptor(device, sampler,
        descriptor_bytes.data(), descriptor_bytes.size()));
    for (const auto byte : descriptor_bytes) assert(byte == 0xa5);
    assert(!osvgpu_vulkan_fixture_encode_descriptor(device,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sampler, descriptor_bytes.data(),
        sampler_descriptor_size));
    for (const auto byte : descriptor_bytes) assert(byte == 0xa5);
    assert(!osvgpu_vulkan_fixture_encode_sampler_descriptor(device, sampler,
        nullptr, sampler_descriptor_size));
    assert(osvgpu_vulkan_fixture_encode_sampler_descriptor(device, sampler,
        descriptor_bytes.data(), sampler_descriptor_size));
    std::array<uint32_t, 7> words{};
    assert(sampler_descriptor_size == sizeof(words));
    std::memcpy(words.data(), descriptor_bytes.data(), sizeof(words));
    const std::array<uint32_t, 7> default_words{0x53414d50, 1, 0, 0, 0, 0, 0};
    assert(words == default_words);
    for (size_t i = sampler_descriptor_size; i < descriptor_bytes.size(); ++i)
        assert(descriptor_bytes[i] == 0xa5);

    VkSamplerCreateInfo ignored_info = sampler_info;
    ignored_info.compareOp = static_cast<VkCompareOp>(256);
    ignored_info.borderColor = static_cast<VkBorderColor>(16);
    VkSampler ignored{};
    assert(create_sampler(device, &ignored_info, nullptr, &ignored) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_encode_sampler_descriptor(device, ignored,
        descriptor_bytes.data(), sampler_descriptor_size));
    std::memcpy(words.data(), descriptor_bytes.data(), sizeof(words));
    assert(words == default_words);
    destroy_sampler(device, ignored, nullptr);
    descriptor_bytes.fill(0xa5);
    assert(!osvgpu_vulkan_fixture_encode_sampler_descriptor(device, ignored,
        descriptor_bytes.data(), sampler_descriptor_size));
    for (const auto byte : descriptor_bytes) assert(byte == 0xa5);

    assert(create_device(physical, &device_info, nullptr, &other_device) == VK_SUCCESS && other_device);
    assert(!osvgpu_vulkan_fixture_encode_sampler_descriptor(other_device, sampler,
        descriptor_bytes.data(), sampler_descriptor_size));
    for (const auto byte : descriptor_bytes) assert(byte == 0xa5);
    reinterpret_cast<PFN_vkDestroyDevice>(gdpa(other_device, "vkDestroyDevice"))(
        other_device, nullptr);

    VkSamplerCreateInfo active_info = sampler_info;
    active_info.magFilter = VK_FILTER_LINEAR;
    active_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    active_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    active_info.compareEnable = VK_TRUE;
    active_info.compareOp = VK_COMPARE_OP_GREATER;
    active_info.borderColor = VK_BORDER_COLOR_INT_OPAQUE_WHITE;
    active_info.minLod = 1.5f;
    active_info.maxLod = 3.25f;
    VkSampler active{};
    assert(create_sampler(device, &active_info, nullptr, &active) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_encode_descriptor(device, VK_DESCRIPTOR_TYPE_SAMPLER, active,
        descriptor_bytes.data(), sampler_descriptor_size));
    std::memcpy(words.data(), descriptor_bytes.data(), sizeof(words));
    assert(words[0] == 0x53414d50 && words[1] == 1);
    assert(words[2] == (1u | (1u << 4) | (3u << 10)));
    assert(words[3] == (1u | (4u << 1) | (5u << 5)));
    assert(words[4] == 0 && words[5] == 0x3fc00000 && words[6] == 0x40500000);
    for (size_t i = sampler_descriptor_size; i < descriptor_bytes.size(); ++i)
        assert(descriptor_bytes[i] == 0xa5);
    destroy_sampler(device, active, nullptr);
    const auto sampler_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(sampler));
    name.objectType = tag.objectType = VK_OBJECT_TYPE_SAMPLER;
    name.objectHandle = tag.objectHandle = sampler_key;
    name.pObjectName = "sampler-lifetime";
    tag.pTag = tag_bytes;
    tag.tagSize = sizeof(tag_bytes);
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &name) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_set_debug_utils_object_tag(device, &tag) == VK_SUCCESS);
    destroy_sampler(device, sampler, nullptr);
    name_size = sizeof(name_out);
    tag_size = sizeof(tag_out);
    assert(!osvgpu_vulkan_fixture_copy_debug_utils_object_name(device,
        VK_OBJECT_TYPE_SAMPLER, sampler_key, name_out, &name_size));
    assert(!osvgpu_vulkan_fixture_copy_debug_utils_object_tag(device,
        VK_OBJECT_TYPE_SAMPLER, sampler_key, tag.tagName, tag_out, &tag_size));

    destroy_event(device, event, nullptr);
    name_size = sizeof(name_out);
    assert(!osvgpu_vulkan_fixture_copy_debug_utils_object_name(device,
        VK_OBJECT_TYPE_EVENT, event_key, name_out, &name_size));
    destroy_device(device, nullptr);
    std::printf("debug_utils_allocator_allocated=%u freed=%u\n",
        allocations.allocated, allocations.freed);
    assert(allocations.allocated == allocations.freed);
    destroy_instance(instance, nullptr);
    std::puts("PASS VK_EXT_debug_utils object metadata fixture: owned handles, copied/replaced/removed names and binary tags, OOM rollback, allocator cleanup, lifetime");
}

static void test_debug_utils_queue_labels(PFN_vkGetInstanceProcAddr gipa,
    void (WINAPI *set_backend)(VkInstance, const osvgpu_vulkan_discovery_backend *))
{
    const char *extensions[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.enabledExtensionCount = 1;
    instance_info.ppEnabledExtensionNames = extensions;
    VkInstance instance{};
    assert(create_debug_utils_instance(&instance_info, nullptr,
        &instance) == VK_SUCCESS && instance);
    assert(set_backend);
    set_backend(instance, &fixture_discovery_backend);
    const auto adapter_devices = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
        gipa(VK_NULL_HANDLE, "vk_icdEnumerateAdapterPhysicalDevices"));
    const auto create_device = reinterpret_cast<PFN_vkCreateDevice>(
        gipa(instance, "vkCreateDevice"));
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    assert(adapter_devices && create_device && gdpa);
    uint32_t physical_count = 1;
    VkPhysicalDevice physical{};
    assert(adapter_devices(instance, luid, &physical_count, &physical) == VK_SUCCESS &&
        physical_count == 1 && physical);
    const auto get_families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    assert(get_families);
    uint32_t family_count = 1;
    VkQueueFamilyProperties family{};
    get_families(physical, &family_count, &family);
    assert(family_count == 1 && family.queueCount == 1 &&
        family.queueFlags == VK_QUEUE_TRANSFER_BIT);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    debug_utils_metadata_allocator_state allocations{};
    VkAllocationCallbacks callbacks{};
    callbacks.pUserData = &allocations;
    callbacks.pfnAllocation = debug_utils_metadata_allocate;
    callbacks.pfnReallocation = debug_utils_metadata_reallocate;
    callbacks.pfnFree = debug_utils_metadata_free;
    VkDevice device{};
    assert(create_device(physical, &device_info, &callbacks, &device) == VK_SUCCESS && device);
    const auto destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(
        gdpa(device, "vkDestroyDevice"));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(
        gdpa(device, "vkGetDeviceQueue"));
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(device, "vkCreateCommandPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(
        gdpa(device, "vkDestroyCommandPool"));
    const auto allocate_buffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(device, "vkAllocateCommandBuffers"));
    const auto begin_buffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        gdpa(device, "vkBeginCommandBuffer"));
    const auto end_buffer = reinterpret_cast<PFN_vkEndCommandBuffer>(
        gdpa(device, "vkEndCommandBuffer"));
    const auto reset_buffer = reinterpret_cast<PFN_vkResetCommandBuffer>(
        gdpa(device, "vkResetCommandBuffer"));
    const auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(instance, "vkDestroyInstance"));
    assert(destroy_device && get_queue && create_pool && destroy_pool &&
        allocate_buffers && begin_buffer && end_buffer && reset_buffer && destroy_instance);
    for (const char *label_command : {"vkQueueBeginDebugUtilsLabelEXT",
             "vkQueueEndDebugUtilsLabelEXT", "vkQueueInsertDebugUtilsLabelEXT",
             "vkCmdBeginDebugUtilsLabelEXT", "vkCmdEndDebugUtilsLabelEXT",
             "vkCmdInsertDebugUtilsLabelEXT"})
        assert(gipa(instance, label_command) && gdpa(device, label_command));

    VkQueue queue{};
    get_queue(device, 0, 0, &queue);
    assert(queue);
    const uint64_t queue_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(queue));
    auto make_label = [](const char *name, float r, float g, float b, float a) {
        VkDebugUtilsLabelEXT info{};
        info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
        info.pLabelName = name;
        info.color[0] = r; info.color[1] = g; info.color[2] = b; info.color[3] = a;
        return info;
    };
    char outer_name[] = "queue-outer";
    VkDebugUtilsLabelEXT label = make_label(outer_name, 0.1f, 0.2f, 0.3f, 0.4f);
    osvgpu_vulkan_fixture_queue_begin_label(queue, &label);
    std::strcpy(outer_name, "changed");
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 1);
    label = make_label("queue-inner", 0.4f, 0.3f, 0.2f, 0.1f);
    osvgpu_vulkan_fixture_queue_begin_label(queue, &label);
    label = make_label("queue-marker", 1.0f, 0.5f, 0.25f, 1.0f);
    osvgpu_vulkan_fixture_queue_insert_label(queue, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 2);
    char active_name[64]{};
    size_t active_name_size = sizeof(active_name);
    float active_color[4]{};
    assert(osvgpu_vulkan_fixture_copy_queue_active_label(queue, 0, active_name,
        &active_name_size, active_color) && std::strcmp(active_name, "queue-inner") == 0);
    assert(osvgpu_vulkan_fixture_copy_queue_active_label(queue, 1, active_name,
        &active_name_size, active_color) && std::strcmp(active_name, "queue-outer") == 0);
    assert(active_color[0] == 0.1f && active_color[1] == 0.2f &&
        active_color[2] == 0.3f && active_color[3] == 0.4f);
    const uint32_t queue_alloc_before_end = allocations.allocated;
    osvgpu_vulkan_fixture_queue_end_label(queue);
    assert(allocations.allocated == queue_alloc_before_end &&
        osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
            queue_key) == 1);
    osvgpu_vulkan_fixture_queue_end_label(queue);
    osvgpu_vulkan_fixture_queue_end_label(queue);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 0);
    assert(osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 0);

    osvgpu_vulkan_fixture_queue_begin_label(queue, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 1);
    allocations.fail_next = true;
    label = make_label("failed-inner", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_queue_begin_label(queue, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 1 && osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 1);
    label = make_label("failed-child", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_queue_begin_label(queue, &label);
    assert(osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 2);
    osvgpu_vulkan_fixture_queue_end_label(queue);
    assert(osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 1 &&
        osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
            queue_key) == 1);
    osvgpu_vulkan_fixture_queue_end_label(queue);
    assert(osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 0 &&
        osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
            queue_key) == 1);
    osvgpu_vulkan_fixture_queue_end_label(queue);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 0);

    const uint32_t loop_alloc_before = allocations.allocated;
    const uint32_t loop_free_before = allocations.freed;
    for (uint32_t i = 0; i < 10000; ++i) {
        label = make_label("queue-loop", 0, 0, 0, 0);
        osvgpu_vulkan_fixture_queue_begin_label(queue, &label);
        osvgpu_vulkan_fixture_queue_insert_label(queue, &label);
        osvgpu_vulkan_fixture_queue_end_label(queue);
    }
    // One block per Begin and one per Insert; End releases both, so repeated
    // insertions cannot accumulate.
    assert(allocations.allocated - loop_alloc_before == 20000 &&
        allocations.freed - loop_free_before == 20000 &&
        osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
            queue_key) == 0);
    for (uint32_t i = 0; i < 140; ++i)
        osvgpu_vulkan_fixture_queue_begin_label(queue, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 128 && osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 12);
    for (uint32_t i = 0; i < 140; ++i) osvgpu_vulkan_fixture_queue_end_label(queue);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
        queue_key) == 0 && osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 0);
    const auto check_event = [](VkDevice target, VkObjectType type, uint64_t handle,
        uint32_t index, uint32_t expected_action, const char *expected_name,
        const float *expected_color) {
        uint32_t action = UINT32_MAX;
        char copied_name[64]{};
        size_t copied_size = sizeof(copied_name);
        float color[4]{};
        assert(osvgpu_vulkan_fixture_copy_label_event(target, type, handle, index,
            &action, copied_name, &copied_size, color));
        assert(action == expected_action);
        if (expected_name) assert(std::strcmp(copied_name, expected_name) == 0);
        else assert(copied_size == 0);
        if (expected_color)
            for (uint32_t i = 0; i < 4; ++i) assert(color[i] == expected_color[i]);
    };
    // An insertion keeps exactly one block however often it repeats, never
    // changes the label stack, and is dropped when its allocation fails.
    const uint32_t insert_alloc_before = allocations.allocated;
    const uint32_t insert_free_before = allocations.freed;
    label = make_label("queue-marker", 1.0f, 0.5f, 0.25f, 1.0f);
    osvgpu_vulkan_fixture_queue_insert_label(queue, &label);
    osvgpu_vulkan_fixture_queue_insert_label(queue, &label);
    assert(allocations.allocated - insert_alloc_before == 2 &&
        allocations.freed - insert_free_before == 1 &&
        osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_QUEUE,
            queue_key) == 0);
    allocations.fail_next = true;
    osvgpu_vulkan_fixture_queue_insert_label(queue, &label);
    assert(allocations.allocated - insert_alloc_before == 2 &&
        allocations.freed - insert_free_before == 2 &&
        osvgpu_vulkan_fixture_queue_label_suppressed_depth(queue) == 0);
    // Left for vkDestroyDevice to release; the final balance check covers it.
    osvgpu_vulkan_fixture_queue_insert_label(queue, &label);

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};
    assert(create_pool(device, &pool_info, &callbacks, &pool) == VK_SUCCESS && pool);
    VkCommandBufferAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate_info.commandPool = pool;
    allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate_info.commandBufferCount = 1;
    VkCommandBuffer command_buffer{};
    assert(allocate_buffers(device, &allocate_info, &command_buffer) == VK_SUCCESS &&
        command_buffer);
    const uint64_t command_key = static_cast<uint64_t>(
        reinterpret_cast<uintptr_t>(command_buffer));
    label = make_label("not-recording", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_cmd_begin_label(command_buffer, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 0);
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    assert(begin_buffer(command_buffer, &begin_info) == VK_SUCCESS);
    char command_outer[] = "command-outer";
    label = make_label(command_outer, 0.15f, 0.25f, 0.35f, 0.45f);
    osvgpu_vulkan_fixture_cmd_begin_label(command_buffer, &label);
    std::strcpy(command_outer, "modified");
    label = make_label("command-marker", 0.5f, 0.6f, 0.7f, 0.8f);
    osvgpu_vulkan_fixture_cmd_insert_label(command_buffer, &label);
    label = make_label("command-inner", 0.9f, 0.8f, 0.7f, 0.6f);
    osvgpu_vulkan_fixture_cmd_begin_label(command_buffer, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 2);
    osvgpu_vulkan_fixture_cmd_end_label(command_buffer);
    osvgpu_vulkan_fixture_cmd_end_label(command_buffer);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 0);
    assert(end_buffer(command_buffer) == VK_SUCCESS);
    label = make_label("after-end", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_cmd_insert_label(command_buffer, &label);
    check_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER, command_key, 0, 0,
        "command-outer", nullptr);
    check_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER, command_key, 1, 2,
        "command-marker", nullptr);
    check_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER, command_key, 2, 0,
        "command-inner", nullptr);
    check_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER, command_key, 3, 1, nullptr, nullptr);
    check_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER, command_key, 4, 1, nullptr, nullptr);
    uint32_t action = 0;
    char event_name[8]{};
    size_t event_name_size = sizeof(event_name);
    assert(!osvgpu_vulkan_fixture_copy_label_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key, 5, &action, event_name, &event_name_size, nullptr));
    const float command_color[4] = {0.15f, 0.25f, 0.35f, 0.45f};
    check_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER, command_key, 0, 0,
        "command-outer", command_color);
    assert(reset_buffer(command_buffer, 0) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 0);
    event_name_size = sizeof(event_name);
    assert(!osvgpu_vulkan_fixture_copy_label_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key, 0, &action, event_name, &event_name_size, nullptr));
    assert(begin_buffer(command_buffer, &begin_info) == VK_SUCCESS);
    label = make_label("rerecord-insert", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_cmd_insert_label(command_buffer, &label);
    assert(end_buffer(command_buffer) == VK_SUCCESS);
    check_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER, command_key, 0, 2,
        "rerecord-insert", nullptr);

    assert(begin_buffer(command_buffer, &begin_info) == VK_SUCCESS);
    label = make_label("command-parent", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_cmd_begin_label(command_buffer, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 1);
    allocations.fail_next = true;
    label = make_label("command-failed-child", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_cmd_begin_label(command_buffer, &label);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 1 &&
        osvgpu_vulkan_fixture_cmd_label_suppressed_depth(command_buffer) == 1);
    label = make_label("command-suppressed-grandchild", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_cmd_begin_label(command_buffer, &label);
    assert(osvgpu_vulkan_fixture_cmd_label_suppressed_depth(command_buffer) == 2);
    osvgpu_vulkan_fixture_cmd_end_label(command_buffer);
    osvgpu_vulkan_fixture_cmd_end_label(command_buffer);
    assert(osvgpu_vulkan_fixture_cmd_label_suppressed_depth(command_buffer) == 0 &&
        osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
            command_key) == 1);
    osvgpu_vulkan_fixture_cmd_end_label(command_buffer);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 0);
    assert(end_buffer(command_buffer) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(reset_buffer(command_buffer, 0) == VK_SUCCESS);

    assert(begin_buffer(command_buffer, &begin_info) == VK_SUCCESS);
    label = make_label("command-end-oom", 0, 0, 0, 0);
    osvgpu_vulkan_fixture_cmd_begin_label(command_buffer, &label);
    allocations.fail_next = true;
    osvgpu_vulkan_fixture_cmd_end_label(command_buffer);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 0);
    assert(end_buffer(command_buffer) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(reset_buffer(command_buffer, 0) == VK_SUCCESS);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 0);

    destroy_pool(device, pool, nullptr);
    assert(osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        command_key) == 0);
    destroy_device(device, nullptr);
    assert(allocations.allocated == allocations.freed);
    destroy_instance(instance, nullptr);
    std::puts("PASS VK_EXT_debug_utils gated labels: bounded queue active regions, allocation-free queue pop, 10000 cycles, nested OOM suppression, command recording OOM, insert no-retention, reset/teardown; transfer queue only");
}

struct TransferRunnerFixture {
    bool zero_devices = false;
    bool cleanup_called = false;
    uint8_t expected[64]{};
    uint8_t source[64]{};
    uint8_t destination[64]{};
    bool select_exact_nonsoftware_osvgpu() {
        using namespace osvgpu_transfer_qualification;
        if (zero_devices) { Identity none{}; return exact_candidate(none, 0x1234, -7); }
        Identity candidate{0x1234, -7, false, true};
        return exact_candidate(candidate, 0x1234, -7);
    }
    bool query_coherent_transfer_profile() { return !zero_devices; }
    bool create_write_bind_buffers() {
        std::memset(source, 0xa1, sizeof(source));
        std::memset(destination, 0x5c, sizeof(destination));
        using namespace osvgpu_transfer_qualification;
        make_payload(expected + 8, 48, 0x21);
        std::memcpy(source + 8, expected + 8, 48);
        return true;
    }
    bool record_copy_submit_and_wait() { std::memcpy(destination + 8, source + 8, 48); return true; }
    bool verify_all_bytes_and_guards() {
        std::memset(expected, 0x5c, 8); std::memset(expected + 56, 0x5c, 8);
        return osvgpu_transfer_qualification::verify_guarded_copy(
            destination, expected, sizeof(expected), 8, 48);
    }
    void cleanup() { cleanup_called = true; }
};

extern "C" bool osvgpu_vulkan_fixture_compute_view();
extern "C" bool osvgpu_vulkan_fixture_compute_tile_abort();
extern "C" PFN_vkVoidFunction osvgpu_vulkan_fixture_native_compute_proc_addr(VkDevice, const char *);

#include "vulkan_wsi_debug_fixture.inc"

int main()
{
    {
        TransferRunnerFixture controlled{};
        assert(osvgpu_transfer_qualification::run_copy(controlled));
        assert(controlled.cleanup_called);
        TransferRunnerFixture zero{}; zero.zero_devices = true;
        assert(!osvgpu_transfer_qualification::run_copy(zero));
        assert(zero.cleanup_called);
    }
    const uint64_t max = UINT64_MAX;
    auto check_qpc = [](uint64_t before, uint64_t middle, uint64_t after,
                        uint64_t frequency, VkResult expected, uint64_t deviation) {
        const qpc_fixture_sample samples[] = {{before, frequency}, {middle, frequency}, {after, frequency}};
        osvgpu_vulkan_fixture_qpc_samples(samples, 3);
        uint64_t value = 77, result = 88;
        assert(osvgpu_vulkan_fixture_calibrate_qpc(&value, &result) == expected);
        if (expected == VK_SUCCESS) assert(value == middle && result == deviation);
        else assert(value == 77 && result == 88);
    };
    check_qpc(100, 103, 110, 10000000, VK_SUCCESS, 1000);
    check_qpc(0, 1, 1, 3, VK_SUCCESS, 333333334);
    check_qpc(2, 2, 2, 1, VK_SUCCESS, 1);
    check_qpc(0, 1, 1, max, VK_SUCCESS, 1);
    check_qpc(0, max, max, 1000000000, VK_SUCCESS, max);
    check_qpc(0, max, max, 999999999, VK_ERROR_UNKNOWN, 0);
    check_qpc(0, 0, 0, 0, VK_ERROR_UNKNOWN, 0);
    check_qpc(2, 2, 1, 1, VK_ERROR_UNKNOWN, 0);
    check_qpc(2, 1, 3, 1, VK_ERROR_UNKNOWN, 0);
    check_qpc(2, 4, 3, 1, VK_ERROR_UNKNOWN, 0);
    const qpc_fixture_sample qpc[] = {{100, 10}, {101, 10}, {102, 10}};
    uint64_t qpc_value = 77, qpc_deviation = 88;
    for (uint32_t count = 0; count < 3; ++count) {
        osvgpu_vulkan_fixture_qpc_samples(qpc, count);
        assert(osvgpu_vulkan_fixture_calibrate_qpc(&qpc_value, &qpc_deviation) == VK_ERROR_UNKNOWN);
    }
    osvgpu_vulkan_fixture_qpc_samples(nullptr, 3);
    assert(osvgpu_vulkan_fixture_calibrate_qpc(&qpc_value, &qpc_deviation) == VK_ERROR_UNKNOWN);
    assert(osvgpu_vulkan_fixture_calibrate_qpc(nullptr, &qpc_deviation) == VK_ERROR_INITIALIZATION_FAILED);
    assert(osvgpu_vulkan_fixture_calibrate_qpc(&qpc_value, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
    const qpc_fixture_sample bad_frequency[] = {{100, 10}, {101, 11}, {102, 10}};
    osvgpu_vulkan_fixture_qpc_samples(bad_frequency, 3);
    assert(osvgpu_vulkan_fixture_calibrate_qpc(&qpc_value, &qpc_deviation) == VK_ERROR_UNKNOWN);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    DXGI_ADAPTER_DESC1 desc{};
    std::wcscpy(desc.Description, L"Open Source vGPU");
    desc.VendorId = 0x10de;
    desc.DeviceId = 0x26b1;
    desc.SubSysId = 0x170e10de;
    desc.AdapterLuid = luid;
    assert(osvgpu_wddm_candidate(desc, luid));
    assert(!osvgpu_wddm_candidate(desc, {luid.LowPart + 1, luid.HighPart}));
    assert(!osvgpu_wddm_candidate(desc, {luid.LowPart, luid.HighPart + 1}));
    desc.Flags = DXGI_ADAPTER_FLAG_SOFTWARE;
    assert(!osvgpu_wddm_candidate(desc, luid));
    desc.Flags = 0;
    desc.SubSysId = 0;
    assert(!osvgpu_wddm_candidate(desc, luid));
    desc.SubSysId = 0x170e10de;
    desc.Description[0] = L'X';
    assert(!osvgpu_wddm_candidate(desc, luid));

    // Exercise queue opening independently of the private copy probe.
    osvgpu_wddm_probe_state queue{};
    D3DKMT_CREATECONTEXT queue_context{};
    const uint32_t feature_word1[] = {
        OSVGPU_UMD_FEATURE_ALPHA_COVERAGE_1X,
        OSVGPU_UMD_FEATURE_ARRAY_SAMPLE,
        OSVGPU_UMD_FEATURE_BC1_PITCH_ANISO,
        OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE,
        OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE,
        OSVGPU_UMD_FEATURE_BC3_MIP_SAMPLE,
        OSVGPU_UMD_FEATURE_BC3_SAMPLE,
        OSVGPU_UMD_FEATURE_BC3_SCENE_DRAW,
        OSVGPU_UMD_FEATURE_BC3_SRGB_DRAW,
        OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE,
        OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY,
        OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY_SAMPLE,
        OSVGPU_UMD_FEATURE_COPY_PAGE,
        OSVGPU_UMD_FEATURE_DISPLAY_ONLY,
        OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE,
        OSVGPU_UMD_FEATURE_GEOMETRY_DRAW,
        OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR,
        OSVGPU_UMD_FEATURE_PITCH_2D_ANISO_16,
        OSVGPU_UMD_FEATURE_RG32_ARRAY_STORAGE,
        OSVGPU_UMD_FEATURE_RG32_FLOAT,
        OSVGPU_UMD_FEATURE_RG32_HORIZONTAL_BLUR,
        OSVGPU_UMD_FEATURE_RG32_SCENE_DRAW,
        OSVGPU_UMD_FEATURE_RG32_VERTICAL_BLUR,
        OSVGPU_UMD_FEATURE_SCENE_SAMPLER,
        OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS,
        OSVGPU_UMD_FEATURE_SPIRV_SUBMIT,
        OSVGPU_UMD_FEATURE_TEXTURE_2D_ANISO,
        OSVGPU_UMD_FEATURE_TILED_ARRAY,
        OSVGPU_UMD_FEATURE_TILED_BC1_SRGB,
        OSVGPU_UMD_FEATURE_TILED_BC3,
        OSVGPU_UMD_FEATURE_TILED_RGBA32_1D,
        OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY,
    };
    const uint32_t feature_word2[] = {
        OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128,
        OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE,
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED,
        OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED,
        OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK,
    };
    const auto check_unique_bits = [](const auto &word) {
        uint32_t seen = 0;
        for (uint32_t bit : word) {
            assert(bit && !(bit & (bit - 1)) && !(seen & bit));
            seen |= bit;
        }
    };
    check_unique_bits(feature_word1);
    check_unique_bits(feature_word2);
    assert(OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 == 1u);
    const UINT graphics_bits = OSVGPU_UMD_FEATURE_SPIRV_SUBMIT |
        OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    for (unsigned profile = 0; profile < 4; ++profile) {
        extra_graphics_features = profile ? graphics_bits : 0;
        extra_graphics_features2 = profile >= 2 ? 0x1cu : 0;
        legacy_copy_pitch = profile == 1 || profile == 2;
        trace.clear();
        assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
            fixture_wddm_calls) == STATUS_SUCCESS && trace == "AQDC");
        assert(queue.copy_pitch128 == !legacy_copy_pitch);
        assert(queue.spirv_submit == (profile != 0) && queue.spirv_render_pass == (profile != 0));
        assert(queue.spirv_extended == (profile >= 2) && queue.spirv_indexed == (profile >= 2) &&
            queue.spirv_attachment_work == (profile >= 2));
        assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS);
    }
    extra_graphics_features = extra_graphics_features2 = 0;
    legacy_copy_pitch = false;
    trace.clear();
    assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
        fixture_wddm_calls) == STATUS_SUCCESS && trace == "AQDC");
    assert(queue.adapter == 11 && queue.device == 22 && queue.context == 33);
    assert(queue_context.pCommandBuffer == &command && queue_context.pAllocationList == refs);
    assert(queue.command_buffer == &command && queue.command_buffer_bytes == sizeof(command) &&
        queue.allocation_list == refs && queue.allocation_list_size == 2);
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        trace == "AQDCcda");
    assert(!queue.pending() && !queue.command_buffer && !queue.allocation_list &&
        !queue.command_buffer_bytes && !queue.allocation_list_size);
    trace.clear();
    assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
        fixture_wddm_calls) == STATUS_SUCCESS && trace == "AQDC");
    fail = 'c';
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_ACCESS_DENIED &&
        trace == "AQDCc" && queue.pending() && queue.context == 33 &&
        queue.command_buffer == &command && queue.allocation_list == refs);
    fail = 0;
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        trace == "AQDCccda" && !queue.pending() && !queue.command_buffer &&
        !queue.allocation_list);
    disable_copy = true;
    trace.clear();
    assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
        fixture_wddm_calls) == STATUS_NOT_SUPPORTED && trace == "AQ");
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        trace == "AQa");
    disable_copy = false;

    const auto open_populated_queue = [&] {
        trace.clear();
        assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
            fixture_wddm_calls) == STATUS_SUCCESS && trace == "AQDC");
        for (UINT i = 0; i < 2; ++i) {
            auto &buffer = queue.buffers[i];
            buffer.backing = VirtualAlloc(nullptr, osvgpu_probe_buffer_bytes,
                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            assert(buffer.backing);
            auto *bytes = static_cast<unsigned char *>(buffer.backing);
            for (UINT j = 0; j < osvgpu_probe_buffer_bytes; ++j)
                bytes[j] = i ? static_cast<unsigned char>(~osvgpu_probe_pattern(j)) :
                    osvgpu_probe_pattern(j);
            assert(osvgpu_create_probe_buffer(queue.device, buffer.backing,
                buffer.allocation, buffer.owned, fixture_wddm_calls) == STATUS_SUCCESS);
        }
        assert(trace == "AQDCST");
    };
    open_populated_queue();
    fail = 'F';
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_NOT_SUPPORTED);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next &&
        queue.command_buffer_bytes == sizeof(command) && queue.allocation_list_size == 2);
    const auto first_command = command;
    D3DDDI_ALLOCATIONLIST first_refs[2];
    std::memcpy(first_refs, refs, sizeof(first_refs));
    fail = 0;
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_final && queue.allocation_list == refs_final &&
        !std::memcmp(&first_command, &command, sizeof(command)) &&
        !std::memcmp(first_refs, refs, sizeof(refs)));
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());

    open_populated_queue();
    simulate_ranged_copy = true;
    const auto before_invalid = trace;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 16, 32, 0) ==
        STATUS_INVALID_PARAMETER);
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 4090, 32, 17) ==
        STATUS_INVALID_PARAMETER);
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 16, 4090, 17) ==
        STATUS_INVALID_PARAMETER);
    assert(trace == before_invalid && queue.command_buffer == &command &&
        queue.allocation_list == refs);
    expected_source_offset = 16; expected_destination_offset = 32;
    expected_copy_bytes = 17;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 16, 32, 17) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next);
    const auto first_ranged_command = command;
    D3DDDI_ALLOCATIONLIST first_ranged_refs[2];
    std::memcpy(first_ranged_refs, refs, sizeof(refs));
    expected_source_offset = 128; expected_destination_offset = 256;
    expected_copy_bytes = 29;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 128, 256, 29) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_final && queue.allocation_list == refs_final &&
        !std::memcmp(&first_ranged_command, &command, sizeof(command)) &&
        !std::memcmp(first_ranged_refs, refs, sizeof(refs)));
    const auto *ranged = static_cast<const unsigned char *>(backing_pages[1]);
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i) {
        const auto expected = i >= 32 && i < 49 ? osvgpu_probe_pattern(16 + i - 32) :
            i >= 256 && i < 285 ? osvgpu_probe_pattern(128 + i - 256) :
            static_cast<unsigned char>(~osvgpu_probe_pattern(i));
        assert(ranged[i] == expected);
    }
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());

    open_populated_queue();
    fail = 'F';
    expected_source_offset = 64; expected_destination_offset = 96;
    expected_copy_bytes = 13;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 64, 96, 13) == STATUS_NOT_SUPPORTED);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next);
    const auto failed_signal_command = command;
    D3DDDI_ALLOCATIONLIST failed_signal_refs[2];
    std::memcpy(failed_signal_refs, refs, sizeof(refs));
    fail = 0;
    expected_source_offset = 192; expected_destination_offset = 320;
    expected_copy_bytes = 11;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 192, 320, 11) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_final && queue.allocation_list == refs_final &&
        !std::memcmp(&failed_signal_command, &command, sizeof(command)) &&
        !std::memcmp(failed_signal_refs, refs, sizeof(refs)));
    ranged = static_cast<const unsigned char *>(backing_pages[1]);
    for (UINT i = 319; i <= 331; ++i)
        assert(ranged[i] == (i >= 320 && i < 331 ?
            osvgpu_probe_pattern(192 + i - 320) :
            static_cast<unsigned char>(~osvgpu_probe_pattern(i))));
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());
    simulate_ranged_copy = false;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;

    open_populated_queue();
    short_next_buffers = true;
    fail = 'F';
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_NOT_SUPPORTED);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next &&
        queue.command_buffer_bytes == sizeof(command) - 1 && queue.allocation_list_size == 1);
    const auto short_trace = trace;
    const auto short_command = command_next;
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_NOT_SUPPORTED &&
        trace == short_trace && !std::memcmp(&short_command, &command_next, sizeof(command_next)));
    fail = 0;
    short_next_buffers = false;
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());

    const HMODULE module = GetModuleHandleW(nullptr);
    const auto probe = reinterpret_cast<NTSTATUS (WINAPI *)(VkInstance, LUID)>(
        reinterpret_cast<void *>(GetProcAddress(module, "osvgpu_vulkan_probe_wddm")));
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(module, "vk_icdGetInstanceProcAddr")));
    const auto set_backend = reinterpret_cast<void (WINAPI *)(
        VkInstance, const osvgpu_vulkan_discovery_backend *)>(
        reinterpret_cast<void *>(GetProcAddress(module, "osvgpu_vulkan_set_discovery_backend")));
    const auto get_properties2_for_test = reinterpret_cast<test_properties2_fn>(
        reinterpret_cast<void *>(GetProcAddress(module, "osvgpu_vulkan_test_get_properties2")));
    const auto enable_external_fixture = reinterpret_cast<enable_external_fixture_fn>(
        reinterpret_cast<void *>(GetProcAddress(module,
            "osvgpu_vulkan_test_enable_external_capabilities")));
    const auto pdpa = reinterpret_cast<physical_device_proc_addr_fn>(
        reinterpret_cast<void *>(GetProcAddress(module, "vk_icdGetPhysicalDeviceProcAddr")));
    assert(probe && gipa && set_backend && get_properties2_for_test &&
        enable_external_fixture && pdpa);
    test_stable_physical_device_identity(gipa, set_backend, get_properties2_for_test,
        enable_external_fixture);
    test_debug_utils_lifecycle(gipa);
    test_debug_utils_object_metadata(gipa, set_backend);
    test_debug_utils_queue_labels(gipa, set_backend);
    test_wsi_debug_public(gipa, set_backend,
        reinterpret_cast<PFN_GetPhysicalDeviceProcAddr>(pdpa));
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    const char *instance_extensions[] = {
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME};
    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.enabledExtensionCount = 2;
    create_info.ppEnabledExtensionNames = instance_extensions;
    VkInstance instance{};
    assert(create && create(&create_info, nullptr, &instance) == VK_SUCCESS);
    discovery_checkpoint("primary backend registration begins");
    set_backend(instance, &fixture_discovery_backend);
    discovery_checkpoint("primary backend registration complete");
    assert(!gipa(instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    assert(destroy);
    const auto adapter_devices = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
        gipa(nullptr, "vk_icdEnumerateAdapterPhysicalDevices"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto create_device_api = reinterpret_cast<PFN_vkCreateDevice>(
        gipa(instance, "vkCreateDevice"));
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    const auto enumerate_groups = reinterpret_cast<PFN_vkEnumeratePhysicalDeviceGroupsKHR>(
        gipa(instance, "vkEnumeratePhysicalDeviceGroupsKHR"));
    assert(adapter_devices && enumerate && create_device_api && gdpa && enumerate_groups);
    uint32_t physical_count = 7;
    disable_copy = true;
    discovery_checkpoint("primary generic count enumeration begins");
    assert(enumerate(instance, &physical_count, nullptr) == VK_SUCCESS && !physical_count);
    discovery_checkpoint("primary generic count enumeration complete");
    const LUID wrong_luid{luid.LowPart + 1, luid.HighPart};
    discovery_checkpoint("wrong-LUID count-only enumeration begins");
    assert(adapter_devices(instance, wrong_luid, &physical_count, nullptr) == VK_SUCCESS &&
        !physical_count);
    discovery_checkpoint("wrong-LUID count-only enumeration complete");
    discovery_checkpoint("failed-probe LUID count-only enumeration begins");
    assert(adapter_devices(instance, luid, &physical_count, nullptr) == VK_SUCCESS &&
        !physical_count);
    discovery_checkpoint("failed-probe LUID count-only enumeration complete");
    discovery_checkpoint("repeat generic count enumeration begins");
    assert(enumerate(instance, &physical_count, nullptr) == VK_SUCCESS && !physical_count);
    discovery_checkpoint("repeat generic count enumeration complete");
    discovery_checkpoint("zero-device groups count enumeration begins");
    assert(enumerate_groups(instance, &physical_count, nullptr) == VK_SUCCESS && !physical_count);
    discovery_checkpoint("zero-device groups count enumeration complete");
    assert(!gipa(instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
    disable_copy = false;
    discovery_checkpoint("successful LUID count-only enumeration begins");
    assert(adapter_devices(instance, luid, &physical_count, nullptr) == VK_SUCCESS &&
        physical_count == 1);
    discovery_checkpoint("successful LUID count-only enumeration complete");
    const auto get_tools = reinterpret_cast<PFN_vkGetPhysicalDeviceToolPropertiesEXT>(
        gipa(instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
    assert(get_tools); // count-only per-LUID discovery advertises the available device extension command
    assert(enumerate(instance, &physical_count, nullptr) == VK_SUCCESS && physical_count == 1);
    physical_count = 0;
    VkPhysicalDevice adapter_canary = reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x1234));
    assert(adapter_devices(instance, luid, &physical_count, &adapter_canary) == VK_INCOMPLETE &&
        physical_count == 0 && adapter_canary == reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x1234)));
    physical_count = 0;
    VkPhysicalDevice generic_canary = reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x5678));
    assert(enumerate(instance, &physical_count, &generic_canary) == VK_INCOMPLETE &&
        physical_count == 0 && generic_canary == reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x5678)));
    uint32_t group_count = 5;
    assert(enumerate_groups(instance, &group_count, nullptr) == VK_SUCCESS && group_count == 1);
    VkBaseOutStructure group_tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
    VkPhysicalDeviceGroupProperties group{};
    group.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    group.pNext = &group_tail;
    group.physicalDeviceCount = 77;
    group_count = 0;
    assert(enumerate_groups(instance, &group_count, &group) == VK_INCOMPLETE && group_count == 0 &&
        group.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES && group.pNext == &group_tail &&
        group.physicalDeviceCount == 77 && group_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
    VkPhysicalDevice physical{};
    physical_count = 1;
    assert(adapter_devices(instance, luid, &physical_count, &physical) == VK_SUCCESS &&
        physical_count == 1 && physical && valid_loader_magic_value(physical));
    test_host_copy_capability_queries(physical);
    test_external_capability_handlers(instance, physical, gipa, pdpa,
        enable_external_fixture);
    VkPhysicalDevice generic_physical{};
    physical_count = 1;
    assert(enumerate(instance, &physical_count, &generic_physical) == VK_SUCCESS &&
        physical_count == 1 && generic_physical == physical);
    VkPhysicalDevice physical_again{};
    physical_count = 1;
    assert(adapter_devices(instance, luid, &physical_count, &physical_again) == VK_SUCCESS &&
        physical_count == 1 && physical_again == physical);
    group_count = 1;
    assert(enumerate_groups(instance, &group_count, &group) == VK_SUCCESS && group_count == 1 &&
        group.physicalDeviceCount == 1 && group.physicalDevices[0] == physical &&
        group.pNext == &group_tail && group_tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
    uint32_t tool_count = 9;
    assert(get_tools(physical, &tool_count, nullptr) == VK_SUCCESS && tool_count == 0);
    VkPhysicalDeviceToolPropertiesEXT tool{};
    tool.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TOOL_PROPERTIES_EXT;
    tool.pNext = &group_tail;
    tool_count = 1;
    assert(get_tools(physical, &tool_count, &tool) == VK_SUCCESS && tool_count == 0 &&
        tool.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TOOL_PROPERTIES_EXT &&
        tool.pNext == &group_tail);
    const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    VkQueueFamilyProperties family{};
    uint32_t family_count = 1;
    families(physical, &family_count, &family);
    assert(family_count == 1 && family.queueFlags == VK_QUEUE_TRANSFER_BIT &&
        family.queueCount == 1);
    if (const char *wire = std::getenv("OSVGPU_C6_ADAPTER_INFO")) {
        const char *expected = std::getenv("OSVGPU_EXPECT_COMPUTE");
        assert(expected && (std::strcmp(expected, "0") == 0 ||
            std::strcmp(expected, "1") == 0));
        const bool enabled = std::strcmp(expected, "1") == 0;
        const char *gate = std::getenv("OSVGPU_EXPECT_TEST_COMPUTE_GATE");
        const bool gate_enabled = !gate || std::strcmp(gate, "1") == 0;
        const bool exposed = gate_enabled && enabled;
        const char *grid_value = std::getenv("OSVGPU_EXPECT_COMPUTE_GRID");
        assert(grid_value && (std::strcmp(grid_value, "0") == 0 ||
            std::strcmp(grid_value, "1") == 0));
        const bool grid_bit = std::strcmp(grid_value, "1") == 0;
        osvgpu_umd_adapter_info adapter_info{};
        assert(std::strlen(wire) == 2 * sizeof(adapter_info));
        auto *bytes = reinterpret_cast<uint8_t *>(&adapter_info);
        for (size_t i = 0; i < sizeof(adapter_info); ++i) {
            const char octet[] = {wire[2 * i], wire[2 * i + 1], '\0'};
            char *end = nullptr;
            const auto value = std::strtoul(octet, &end, 16);
            assert(end == octet + 2 && value <= UINT8_MAX);
            bytes[i] = static_cast<uint8_t>(value);
        }
        const char *static_value = std::getenv("OSVGPU_EXPECT_STATIC_STORE");
        if (static_value) {
            assert(std::strcmp(static_value, "0") == 0 || std::strcmp(static_value, "1") == 0);
            assert(!!(adapter_info.reserved & 0x80u) == (std::strcmp(static_value, "1") == 0));
        }
        const bool static_bit = (adapter_info.reserved & 0x80u) != 0;
        const bool tile_bit = (adapter_info.reserved & 0x4000u) != 0;
        const bool grid = enabled && grid_bit && !tile_bit;
        const char *pitch_value = std::getenv("OSVGPU_EXPECT_COPY_PITCH128");
        assert(pitch_value && (std::strcmp(pitch_value, "0") == 0 ||
            std::strcmp(pitch_value, "1") == 0));
        const bool pitch128 = std::strcmp(pitch_value, "1") == 0;
        // Assert the actual byte-20 wire assignment independently of the macros.
        static_assert(sizeof(adapter_info) == 28 && offsetof(osvgpu_umd_adapter_info, reserved) == 20 &&
            offsetof(osvgpu_umd_adapter_info, features3) == 24);
        assert((adapter_info.reserved & 0x23u) ==
            (pitch128 ? 1u : 0u) + (enabled ? 2u : 0u) + (grid_bit ? 0x20u : 0u));
        assert(!!(adapter_info.features & OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY) == pitch128);

        // A build without the copy switch lacks physical-device discovery.
        // First exercise its exact query through the context consumer, then
        // model old copy support with the same unmodified sixth word.
        query_override = &adapter_info;
        if (!pitch128) {
            osvgpu_wddm_probe_state disabled{};
            D3DKMT_CREATECONTEXT context_info{};
            assert(osvgpu_open_wddm_transfer_queue(luid, disabled, context_info,
                fixture_wddm_calls) == STATUS_NOT_SUPPORTED);
            assert(osvgpu_cleanup_wddm_probe(disabled, fixture_wddm_calls) == STATUS_SUCCESS);
            adapter_info.features |= OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
        }
        const auto create = reinterpret_cast<PFN_vkCreateDevice>(gipa(instance, "vkCreateDevice"));
        const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
            gipa(instance, "vkGetDeviceProcAddr"));
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            gipa(instance, "vkGetPhysicalDeviceProperties"));
        assert(create && gdpa && properties);
        const float priority = 1.0f;
        const VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            nullptr, 0, 0, 1, &priority};
        VkDeviceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue;
        const bool native_graphics =
            (adapter_info.features & OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS) != 0;
        for (bool graphics : {native_graphics, !native_graphics}) {
            if (graphics) adapter_info.features |= OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
            else adapter_info.features &= ~OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
            family_count = 1;
            families(physical, &family_count, &family);
            assert(family_count == 1 && family.queueCount == 1 &&
                !!(family.queueFlags & VK_QUEUE_COMPUTE_BIT) == exposed &&
                !!(family.queueFlags & VK_QUEUE_GRAPHICS_BIT) == graphics);
            assert(!!gipa(instance, "vkCmdDispatch") == exposed &&
                !!gipa(instance, "vkCreateComputePipelines") == exposed);
            osvgpu_wddm_probe_state negotiated{};
            D3DKMT_CREATECONTEXT context_info{};
            assert(osvgpu_open_wddm_transfer_queue(luid, negotiated, context_info,
                fixture_wddm_calls) == STATUS_SUCCESS);
            assert(negotiated.spirv_compute_store == enabled && negotiated.copy_pitch128 == pitch128 &&
                negotiated.spirv_compute_grid == grid &&
                negotiated.spirv_compute_tiles == (enabled && tile_bit) &&
                negotiated.spirv_compute_static_store == (enabled && static_bit));
            assert(osvgpu_cleanup_wddm_probe(negotiated, fixture_wddm_calls) == STATUS_SUCCESS);
            VkDevice device = VK_NULL_HANDLE;
            assert(create(physical, &info, nullptr, &device) == VK_SUCCESS);
            assert(!!osvgpu_vulkan_fixture_native_compute_proc_addr(device, "vkCmdDispatch") == exposed &&
                !!osvgpu_vulkan_fixture_native_compute_proc_addr(device, "vkCreateComputePipelines") == exposed);
            const auto destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(
                gdpa(device, "vkDestroyDevice"));
            assert(destroy_device);
            destroy_device(device, nullptr);
            if (exposed) {
                VkPhysicalDeviceProperties observed{};
                properties(physical, &observed);
                assert(observed.limits.optimalBufferCopyOffsetAlignment == (graphics ? 4 : 1) &&
                    observed.limits.optimalBufferCopyRowPitchAlignment == (graphics ? 4 : 1));
                assert(observed.limits.maxComputeWorkGroupInvocations == (grid ? 2u : 1u));
                for (unsigned axis = 0; axis < 3; ++axis) {
                    assert(observed.limits.maxComputeWorkGroupCount[axis] == (grid ? 4u : 65535u));
                    assert(observed.limits.maxComputeWorkGroupSize[axis] ==
                        (grid && axis == 0 ? 2u : 1u));
                }
            }
        }
        query_override = nullptr;
        std::printf("C6_TO_ICD_COMPUTE_CAPABILITY=PASS enabled=%d pitch128=%d grid_bit=%d\n",
            enabled, pitch128, grid_bit);
        std::printf("C6_TO_ICD_STATIC_STORE=PASS enabled=%d pitch128=%d grid_bit=%d static_bit=%d\n",
            enabled, pitch128, grid_bit, static_bit);
        if (gate_enabled) {
            assert(osvgpu_vulkan_fixture_compute_view());
            assert(osvgpu_vulkan_fixture_compute_tile_abort());
            std::puts("COMPUTE_TILE_ABORT=PASS");
            std::puts("COMPUTE_DESCRIPTOR_PACKET=PASS");
        }
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    const auto enumerate_device_extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        gipa(instance, "vkEnumerateDeviceExtensionProperties"));
    assert(enumerate_device_extensions);
    uint32_t extension_count = 0;
    assert(enumerate_device_extensions(physical, nullptr, &extension_count, nullptr) ==
        VK_SUCCESS && extension_count == 23);
    VkExtensionProperties extensions[23]{};
    extension_count = 1;
    assert(enumerate_device_extensions(physical, nullptr, &extension_count, extensions) ==
        VK_INCOMPLETE && extension_count == 1 &&
        std::strcmp(extensions[0].extensionName, VK_KHR_MAINTENANCE1_EXTENSION_NAME) == 0);
    extension_count = 23;
    assert(enumerate_device_extensions(physical, nullptr, &extension_count, extensions) ==
        VK_SUCCESS && extension_count == 23 &&
        std::strcmp(extensions[0].extensionName, VK_KHR_MAINTENANCE1_EXTENSION_NAME) == 0 &&
        std::strcmp(extensions[1].extensionName, VK_KHR_BIND_MEMORY_2_EXTENSION_NAME) == 0 &&
        std::strcmp(extensions[2].extensionName, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME) == 0 &&
        std::strcmp(extensions[3].extensionName, VK_EXT_TOOLING_INFO_EXTENSION_NAME) == 0 &&
        extensions[3].specVersion == VK_EXT_TOOLING_INFO_SPEC_VERSION &&
        std::strcmp(extensions[4].extensionName,
            VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME) == 0 &&
        extensions[4].specVersion == VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_SPEC_VERSION &&
        std::strcmp(extensions[5].extensionName, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME) == 0 &&
        extensions[5].specVersion == VK_KHR_MAP_MEMORY_2_SPEC_VERSION &&
        std::strcmp(extensions[6].extensionName, VK_EXT_PRIVATE_DATA_EXTENSION_NAME) == 0 &&
        extensions[6].specVersion == VK_EXT_PRIVATE_DATA_SPEC_VERSION &&
        std::strcmp(extensions[7].extensionName,
            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0 &&
        extensions[7].specVersion == VK_KHR_DEFERRED_HOST_OPERATIONS_SPEC_VERSION &&
        std::strcmp(extensions[8].extensionName, VK_KHR_MAINTENANCE3_EXTENSION_NAME) == 0 &&
        extensions[8].specVersion == VK_KHR_MAINTENANCE3_SPEC_VERSION &&
        std::strcmp(extensions[9].extensionName, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME) == 0 &&
        extensions[9].specVersion == VK_EXT_MEMORY_PRIORITY_SPEC_VERSION &&
        std::strcmp(extensions[10].extensionName,
            VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME) == 0 &&
        extensions[10].specVersion == VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_SPEC_VERSION &&
        std::strcmp(extensions[11].extensionName, VK_AMD_BUFFER_MARKER_EXTENSION_NAME) == 0 &&
        extensions[11].specVersion == VK_AMD_BUFFER_MARKER_SPEC_VERSION &&
        std::strcmp(extensions[12].extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0 &&
        extensions[12].specVersion == VK_EXT_MEMORY_BUDGET_SPEC_VERSION &&
        std::strcmp(extensions[13].extensionName,
            VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME) == 0 &&
        extensions[13].specVersion == VK_KHR_DEDICATED_ALLOCATION_SPEC_VERSION &&
        std::strcmp(extensions[14].extensionName, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME) == 0 &&
        extensions[14].specVersion == VK_KHR_TIMELINE_SEMAPHORE_SPEC_VERSION &&
        std::strcmp(extensions[15].extensionName, VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME) == 0 &&
        extensions[15].specVersion == VK_KHR_COPY_COMMANDS_2_SPEC_VERSION &&
        std::strcmp(extensions[16].extensionName,
            VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME) == 0 &&
        extensions[16].specVersion == VK_KHR_FORMAT_FEATURE_FLAGS_2_SPEC_VERSION &&
        std::strcmp(extensions[17].extensionName, VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME) == 0 &&
        extensions[17].specVersion == VK_EXT_HOST_IMAGE_COPY_SPEC_VERSION &&
        std::strcmp(extensions[18].extensionName, VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME) == 0 &&
        std::strcmp(extensions[19].extensionName, VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME) == 0 &&
        std::strcmp(extensions[20].extensionName,
            VK_EXT_GLOBAL_PRIORITY_QUERY_EXTENSION_NAME) == 0 &&
        std::strcmp(extensions[21].extensionName,
            VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME) == 0 &&
        extensions[21].specVersion == VK_KHR_IMAGE_FORMAT_LIST_SPEC_VERSION &&
        std::strcmp(extensions[22].extensionName, VK_EXT_VALIDATION_CACHE_EXTENSION_NAME) == 0 &&
        extensions[22].specVersion == VK_EXT_VALIDATION_CACHE_SPEC_VERSION);
    test_global_priority_requests(physical, create_device_api,
        reinterpret_cast<PFN_vkDestroyDevice>(gipa(instance, "vkDestroyDevice")));
    for (const auto &extension : extensions) {
        assert(std::strcmp(extension.extensionName, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) &&
            std::strcmp(extension.extensionName, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME));
    }
    /* The host calibration helper is fixture-only. Without a monotonic device
     * timer neither KHR nor EXT may be advertised or resolved publicly. */
    assert(!pdpa(instance, "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR") &&
        !pdpa(instance, "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"));
    const char *device_extensions[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_EXT_TOOLING_INFO_EXTENSION_NAME,
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME};
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = 5;
    device_info.ppEnabledExtensionNames = device_extensions;
    test_timeline_host_semaphores(gipa, instance, physical, &queue_info,
        create_device_api, reinterpret_cast<PFN_vkDestroyDevice>(
            gipa(instance, "vkDestroyDevice")));
    const char *maintenance_only[] = { VK_KHR_MAINTENANCE1_EXTENSION_NAME };
    VkDeviceCreateInfo gated_info = device_info;
    gated_info.enabledExtensionCount = 1;
    gated_info.ppEnabledExtensionNames = maintenance_only;
    VkDevice gated_device{};
    assert(create_device_api(physical, &gated_info, nullptr, &gated_device) == VK_SUCCESS);
    assert(!gdpa(gated_device, "vkBindBufferMemory2KHR") &&
        !gdpa(gated_device, "vkBindImageMemory2KHR") &&
        !gdpa(gated_device, "vkGetBufferMemoryRequirements2KHR") &&
        !gdpa(gated_device, "vkGetImageMemoryRequirements2KHR") &&
        !gdpa(gated_device, "vkCreateDescriptorUpdateTemplateKHR") &&
        !gdpa(gated_device, "vkDestroyDescriptorUpdateTemplateKHR") &&
        !gdpa(gated_device, "vkUpdateDescriptorSetWithTemplateKHR"));
#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
    assert(!gdpa(gated_device, "vkGetDeviceBufferMemoryRequirements") &&
        !gdpa(gated_device, "vkGetDeviceBufferMemoryRequirementsKHR") &&
        !gdpa(gated_device, "vkGetDeviceImageMemoryRequirements") &&
        !gdpa(gated_device, "vkGetDeviceImageMemoryRequirementsKHR"));
    VkDeviceCreateInfo requirement_fixture_info = device_info;
    requirement_fixture_info.enabledExtensionCount = 3;
    requirement_fixture_info.ppEnabledExtensionNames = device_extensions;
    VkDevice requirement_fixture_device{};
    assert(create_device_api(physical, &requirement_fixture_info, nullptr,
        &requirement_fixture_device) == VK_SUCCESS && requirement_fixture_device);
    assert(gdpa(requirement_fixture_device, "vkGetDeviceBufferMemoryRequirements") &&
        gdpa(requirement_fixture_device, "vkGetDeviceBufferMemoryRequirementsKHR") &&
        gdpa(requirement_fixture_device, "vkGetDeviceImageMemoryRequirements") &&
        gdpa(requirement_fixture_device, "vkGetDeviceImageMemoryRequirementsKHR"));
    const auto destroy_requirement_fixture_device = reinterpret_cast<PFN_vkDestroyDevice>(
        gdpa(requirement_fixture_device, "vkDestroyDevice"));
    assert(destroy_requirement_fixture_device);
    destroy_requirement_fixture_device(requirement_fixture_device, nullptr);
#endif
    const auto get_sparse_core_gated = reinterpret_cast<PFN_vkGetImageSparseMemoryRequirements>(
        gdpa(gated_device, "vkGetImageSparseMemoryRequirements"));
    assert(get_sparse_core_gated &&
        !gdpa(gated_device, "vkGetImageSparseMemoryRequirements2KHR") &&
        gipa(instance, "vkGetImageSparseMemoryRequirements") ==
            reinterpret_cast<PFN_vkVoidFunction>(get_sparse_core_gated));
    const auto create_image_gated = reinterpret_cast<PFN_vkCreateImage>(
        gdpa(gated_device, "vkCreateImage"));
    const auto destroy_image_gated = reinterpret_cast<PFN_vkDestroyImage>(
        gdpa(gated_device, "vkDestroyImage"));
    assert(create_image_gated && destroy_image_gated);
    VkImageCreateInfo sparse_query_image_info{};
    sparse_query_image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    sparse_query_image_info.imageType = VK_IMAGE_TYPE_2D;
    sparse_query_image_info.format = VK_FORMAT_R8_UNORM;
    sparse_query_image_info.extent = {4, 2, 1};
    sparse_query_image_info.mipLevels = sparse_query_image_info.arrayLayers = 1;
    sparse_query_image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    sparse_query_image_info.tiling = VK_IMAGE_TILING_LINEAR;
    sparse_query_image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    sparse_query_image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sparse_query_image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage gated_image{};
    assert(create_image_gated(gated_device, &sparse_query_image_info, nullptr,
        &gated_image) == VK_SUCCESS && gated_image);
    uint32_t gated_sparse_count = 5;
    get_sparse_core_gated(gated_device, gated_image, &gated_sparse_count, nullptr);
    assert(gated_sparse_count == 0);
    VkSparseImageMemoryRequirements gated_sparse_canary{};
    std::memset(&gated_sparse_canary, 0xc3, sizeof(gated_sparse_canary));
    get_sparse_core_gated(gated_device, gated_image, &gated_sparse_count,
        &gated_sparse_canary);
    assert(gated_sparse_count == 0);
    const auto *gated_sparse_bytes = reinterpret_cast<const unsigned char *>(
        &gated_sparse_canary);
    for (size_t i = 0; i < sizeof(gated_sparse_canary); ++i)
        assert(gated_sparse_bytes[i] == 0xc3);
    destroy_image_gated(gated_device, gated_image, nullptr);
    const auto destroy_device_for_memory = reinterpret_cast<PFN_vkDestroyDevice>(
        gipa(instance, "vkDestroyDevice"));
    assert(destroy_device_for_memory);
    const char *extension_commands[] = { "vkGetBufferMemoryRequirements2KHR",
        "vkGetImageMemoryRequirements2KHR", "vkGetImageSparseMemoryRequirements2KHR",
        "vkBindBufferMemory2KHR", "vkBindImageMemory2KHR" };
    for (const char *name : extension_commands) assert(gipa(instance, name));
    destroy_device_for_memory(gated_device, nullptr);
    test_graphics_buffer_binding(gdpa, create_device_api, destroy_device_for_memory,
        physical, device_info);
    test_public_buffer_memory(gipa, gdpa, create_device_api, destroy_device_for_memory,
        instance, physical, device_info);
    test_public_linear_images(gipa, gdpa, create_device_api, destroy_device_for_memory,
        instance, physical, device_info);
    test_shader_module_lifecycle(gipa, gdpa, create_device_api, destroy_device_for_memory,
        instance, physical, device_info);
    test_graphics_view_lifetimes(gipa, gdpa, create_device_api, destroy_device_for_memory,
        instance, physical, device_info);
    fixture_graphics_capable = true;
    test_sampler_lifecycle(gipa, gdpa, create_device_api, destroy_device_for_memory,
        instance, physical, device_info);
    fixture_graphics_capable = false;
    test_shader_module_device_allocator_inheritance(gdpa, create_device_api,
        destroy_device_for_memory, physical, device_info);
    test_shader_module_instance_allocator_inheritance(gipa, create_device_api,
        destroy_device_for_memory, set_backend, device_info);
    test_public_host_events(gipa, gdpa, create_device_api, destroy_device_for_memory,
        set_backend, instance, physical, device_info);
    test_public_pipeline_caches(gipa, gdpa, create_device_api, destroy_device_for_memory,
        instance, physical, device_info, set_backend);
    test_public_pipeline_layouts(gipa, gdpa, create_device_api, destroy_device_for_memory,
        set_backend, instance, physical, device_info);
    test_public_descriptor_pool_lifecycle(gipa, gdpa, create_device_api,
        destroy_device_for_memory, set_backend, instance, physical, device_info);
    VkDevice vk_device{};
    queue_info.queueFamilyIndex = 1;
    assert(create_device_api(physical, &device_info, nullptr, &vk_device) ==
        VK_ERROR_INITIALIZATION_FAILED && !vk_device);
    queue_info.queueFamilyIndex = 0;
    queue_info.queueCount = 2;
    assert(create_device_api(physical, &device_info, nullptr, &vk_device) ==
        VK_ERROR_INITIALIZATION_FAILED && !vk_device);
    queue_info.queueCount = 1;
    device_allocator_state device_memory{};
    VkAllocationCallbacks device_callbacks{};
    device_callbacks.pUserData = &device_memory;
    device_callbacks.pfnAllocation = device_allocate;
    device_callbacks.pfnFree = device_free;
    trace.clear();
    module_pin_attempts = 0;
    fail_module_pin = true;
    assert(create_device_api(physical, &device_info, &device_callbacks, &vk_device) ==
        VK_ERROR_INITIALIZATION_FAILED && !vk_device && trace.empty() &&
        device_memory.allocated == 1 && device_memory.freed == 1 && module_pin_attempts == 1);
    fail_module_pin = false;
    device_memory = {};
    assert(create_device_api(physical, &device_info, &device_callbacks, &vk_device) == VK_SUCCESS &&
        vk_device && trace == "AQDC" && valid_loader_magic_value(vk_device));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(vk_device, "vkGetDeviceQueue"));
    const auto get_queue_instance = reinterpret_cast<PFN_vkGetDeviceQueue>(
        gipa(instance, "vkGetDeviceQueue"));
    const auto destroy_instance_route = reinterpret_cast<PFN_vkDestroyDevice>(
        gipa(instance, "vkDestroyDevice"));
    const auto gdpa_instance_route = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    // A Vulkan 1.1 name does not resolve on the 1.0 device.
    assert(!gdpa(vk_device, "vkGetDeviceQueue2"));
    const auto get_queue2 = osvgpu_vulkan_fixture_device_queue2();
    const auto destroy_device_api = reinterpret_cast<PFN_vkDestroyDevice>(
        gdpa(vk_device, "vkDestroyDevice"));
    assert(get_queue && get_queue_instance && get_queue2 && destroy_device_api &&
        destroy_instance_route && gdpa_instance_route &&
        gdpa_instance_route(vk_device, "vkGetDeviceQueue") &&
        gdpa(vk_device, "vkQueueSubmit"));
    VkQueue vk_queue{};
    get_queue(vk_device, 0, 0, &vk_queue);
    assert(vk_queue && valid_loader_magic_value(vk_queue));
    VkQueue again{};
    get_queue(vk_device, 0, 0, &again);
    assert(again == vk_queue);
    get_queue_instance(vk_device, 0, 0, &again);
    assert(again == vk_queue);
    get_queue(vk_device, 1, 0, &again); assert(!again);
    get_queue(vk_device, 0, 1, &again); assert(!again);
    VkDeviceQueueInfo2 queue_info2{};
    queue_info2.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2;
    get_queue2(vk_device, &queue_info2, &again); assert(again == vk_queue);
    queue_info2.queueIndex = 1;
    get_queue2(vk_device, &queue_info2, &again); assert(!again);
    VkDevice sibling{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &sibling) == VK_SUCCESS &&
        sibling && sibling != vk_device && device_memory.allocated == 2);
    VkQueue sibling_queue{};
    get_queue(sibling, 0, 0, &sibling_queue);
    assert(sibling_queue && sibling_queue != vk_queue);
    fail = 'c';
    destroy_device_api(vk_device, nullptr);
    assert(device_memory.freed == 1 && trace == "AQDCAQDCc");
    fail = 0;
    trace.clear();
    VkDevice successor{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &successor) == VK_SUCCESS &&
        successor && trace == "cdaAQDC" && device_memory.allocated == 3 &&
        device_memory.freed == 1);
    get_queue(sibling, 0, 0, &again);
    assert(again == sibling_queue);
    destroy_device_api(successor, nullptr);
    destroy_device_api(sibling, nullptr);
    assert(device_memory.freed == 3 && trace == "cdaAQDCcdacda");

    for (const char *name : {"vkGetCalibratedTimestampsKHR", "vkGetCalibratedTimestampsEXT"}) {
        assert(!gipa(instance, name) && !gdpa(vk_device, name));
    }
    test_empty_submissions(gdpa,create_device_api,destroy_device_api,physical,device_info);
    trace.clear();
    VkDevice transfer_device{};
    assert(create_device_api(physical, &device_info, nullptr, &transfer_device) == VK_SUCCESS &&
        transfer_device && trace == "AQDC");
    auto *source_bytes = static_cast<unsigned char *>(VirtualAlloc(nullptr,
        osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto *destination_bytes = static_cast<unsigned char *>(VirtualAlloc(nullptr,
        osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    assert(source_bytes && destination_bytes);
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i) {
        source_bytes[i] = osvgpu_probe_pattern(i);
        destination_bytes[i] = static_cast<unsigned char>(~osvgpu_probe_pattern(i));
    }
    VkBuffer source_buffer{}, destination_buffer{};
    assert(osvgpu_vulkan_fixture_attach_buffers(transfer_device, source_bytes,
        destination_bytes, &source_buffer, &destination_buffer) == STATUS_SUCCESS &&
        source_buffer && destination_buffer && trace == "AQDCST");
    VkQueue transfer_queue{};
    get_queue_instance(transfer_device, 0, 0, &transfer_queue);
    assert(transfer_queue);
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(transfer_device, "vkCreateCommandPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(
        gdpa(transfer_device, "vkDestroyCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(transfer_device, "vkAllocateCommandBuffers"));
    const auto begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        gdpa(transfer_device, "vkBeginCommandBuffer"));
    const auto copy = reinterpret_cast<PFN_vkCmdCopyBuffer>(
        gdpa(transfer_device, "vkCmdCopyBuffer"));
    const auto set_event = osvgpu_vulkan_fixture_cmd_set_event;
    const auto reset_event = osvgpu_vulkan_fixture_cmd_reset_event;
    const auto wait_events = osvgpu_vulkan_fixture_cmd_wait_events;
    const auto create_event = reinterpret_cast<PFN_vkCreateEvent>(
        gdpa(transfer_device, "vkCreateEvent"));
    const auto destroy_event = reinterpret_cast<PFN_vkDestroyEvent>(
        gdpa(transfer_device, "vkDestroyEvent"));
    const auto get_event_status = reinterpret_cast<PFN_vkGetEventStatus>(
        gdpa(transfer_device, "vkGetEventStatus"));
    const auto end = reinterpret_cast<PFN_vkEndCommandBuffer>(
        gdpa(transfer_device, "vkEndCommandBuffer"));
    const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(
        gdpa(transfer_device, "vkQueueSubmit"));
    assert(create_pool && destroy_pool && allocate_commands && begin && copy && set_event &&
        reset_event && wait_events && create_event && destroy_event && get_event_status && end &&
        submit && gipa(instance, "vkQueueSubmit") && gipa(instance, "vkCmdCopyBuffer"));
    const auto wait_queue = reinterpret_cast<PFN_vkQueueWaitIdle>(
        gdpa(transfer_device, "vkQueueWaitIdle"));
    const auto wait_device = reinterpret_cast<PFN_vkDeviceWaitIdle>(
        gdpa(transfer_device, "vkDeviceWaitIdle"));
    assert(wait_queue && wait_device &&
        gipa(instance, "vkQueueWaitIdle") == reinterpret_cast<PFN_vkVoidFunction>(wait_queue) &&
        gipa(instance, "vkDeviceWaitIdle") == reinterpret_cast<PFN_vkVoidFunction>(wait_device));
    assert(!gipa(nullptr, "vkQueueWaitIdle") && !gipa(nullptr, "vkDeviceWaitIdle") &&
        !gdpa(VK_NULL_HANDLE, "vkQueueWaitIdle"));
    const auto initial_trace = trace;
    assert(wait_queue(transfer_queue) == VK_SUCCESS && wait_device(transfer_device) == VK_SUCCESS &&
        trace == initial_trace);
    const auto reset_pool = reinterpret_cast<PFN_vkResetCommandPool>(gdpa(transfer_device,"vkResetCommandPool"));
    const auto reset_buffer = reinterpret_cast<PFN_vkResetCommandBuffer>(gdpa(transfer_device,"vkResetCommandBuffer"));
    assert(reset_pool && reset_buffer && gipa(instance,"vkResetCommandPool")==reinterpret_cast<PFN_vkVoidFunction>(reset_pool) &&
        gipa(instance,"vkResetCommandBuffer")==reinterpret_cast<PFN_vkVoidFunction>(reset_buffer));
    assert(!gipa(nullptr,"vkResetCommandPool") && !gipa(nullptr,"vkResetCommandBuffer"));
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool{};
    assert(create_pool(transfer_device, &pool_info, nullptr, &pool) == VK_SUCCESS && pool);
    assert(reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    VkCommandBuffer recorded{};
    assert(allocate_commands(transfer_device, &command_info, &recorded) == VK_SUCCESS &&
        recorded && valid_loader_magic_value(recorded));
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &recorded;
    VkEventCreateInfo event_info{};
    event_info.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    VkEvent command_event{};
    assert(create_event(transfer_device, &event_info, nullptr, &command_event) == VK_SUCCESS &&
        command_event && get_event_status(transfer_device, command_event) == VK_EVENT_RESET);
    // The instance lookup of a graphics queue command asks the adapter for its
    // capability: one open, query and close each, and nothing else.
    const auto before_event_lookups = trace;
    for (const char *name : {"vkCmdSetEvent", "vkCmdResetEvent", "vkCmdWaitEvents"})
        assert(!gipa(instance, name) && !gdpa(transfer_device, name));
    assert(trace == before_event_lookups + "AQaAQaAQa");
    trace = before_event_lookups;
    assert(begin(recorded, &begin_info) == VK_SUCCESS);
    set_event(recorded, command_event, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    assert(end(recorded) == VK_ERROR_INITIALIZATION_FAILED &&
        get_event_status(transfer_device, command_event) == VK_EVENT_RESET);
    assert(reset_pool(transfer_device, pool, 0) == VK_SUCCESS);
    assert(begin(recorded, &begin_info) == VK_SUCCESS);
    reset_event(recorded, command_event, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    assert(end(recorded) == VK_ERROR_INITIALIZATION_FAILED &&
        get_event_status(transfer_device, command_event) == VK_EVENT_RESET);
    assert(reset_pool(transfer_device, pool, 0) == VK_SUCCESS);
    assert(begin(recorded, &begin_info) == VK_SUCCESS);
    wait_events(recorded, 1, &command_event, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, nullptr, 0, nullptr, 0, nullptr);
    assert(end(recorded) == VK_ERROR_INITIALIZATION_FAILED &&
        get_event_status(transfer_device, command_event) == VK_EVENT_RESET);
    assert(reset_pool(transfer_device, pool, 0) == VK_SUCCESS);
    simulate_ranged_copy = true;
    const VkBufferCopy event_copy{512, 1024, 13};
    expected_source_offset = static_cast<UINT>(event_copy.srcOffset);
    expected_destination_offset = static_cast<UINT>(event_copy.dstOffset);
    expected_copy_bytes = static_cast<UINT>(event_copy.size);
    assert(begin(recorded, &begin_info) == VK_SUCCESS);
    copy(recorded, source_buffer, destination_buffer, 1, &event_copy);
    set_event(recorded, command_event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end(recorded) == VK_SUCCESS &&
        get_event_status(transfer_device, command_event) == VK_EVENT_RESET);
    VkSemaphore invalid_wait = reinterpret_cast<VkSemaphore>(static_cast<uintptr_t>(1));
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo rejected_event_submit = submit_info;
    rejected_event_submit.waitSemaphoreCount = 1;
    rejected_event_submit.pWaitSemaphores = &invalid_wait;
    rejected_event_submit.pWaitDstStageMask = &wait_stage;
    const auto before_rejected_event_submit = trace;
    assert(submit(transfer_queue, 1, &rejected_event_submit, VK_NULL_HANDLE) ==
        VK_ERROR_INITIALIZATION_FAILED && trace == before_rejected_event_submit &&
        get_event_status(transfer_device, command_event) == VK_EVENT_RESET);
    assert(submit(transfer_queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
        get_event_status(transfer_device, command_event) == VK_EVENT_SET &&
        destination_bytes[event_copy.dstOffset] == source_bytes[event_copy.srcOffset]);
    for (uint32_t i = 0; i < event_copy.size; ++i)
        destination_bytes[event_copy.dstOffset + i] = static_cast<unsigned char>(
            ~osvgpu_probe_pattern(static_cast<UINT>(event_copy.dstOffset + i)));
    assert(reset_pool(transfer_device, pool, 0) == VK_SUCCESS &&
        begin(recorded, &begin_info) == VK_SUCCESS);
    VkMemoryBarrier transfer_event_barrier{};
    transfer_event_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    transfer_event_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    transfer_event_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    wait_events(recorded, 1, &command_event, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 1, &transfer_event_barrier, 0, nullptr,
        0, nullptr);
    assert(end(recorded) == VK_SUCCESS &&
        get_event_status(transfer_device, command_event) == VK_EVENT_SET);
    const auto before_event_wait_submit = trace;
    assert(submit(transfer_queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
        trace == before_event_wait_submit &&
        get_event_status(transfer_device, command_event) == VK_EVENT_SET);
    assert(reset_pool(transfer_device, pool, 0) == VK_SUCCESS &&
        begin(recorded, &begin_info) == VK_SUCCESS);
    reset_event(recorded, command_event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(end(recorded) == VK_SUCCESS &&
        get_event_status(transfer_device, command_event) == VK_EVENT_SET);
    const auto before_event_reset_submit = trace;
    assert(submit(transfer_queue, 1, &submit_info, VK_NULL_HANDLE) == VK_SUCCESS &&
        trace == before_event_reset_submit &&
        get_event_status(transfer_device, command_event) == VK_EVENT_RESET);
    assert(reset_pool(transfer_device, pool, 0) == VK_SUCCESS);
    simulate_ranged_copy = false;
    destroy_event(transfer_device, command_event, nullptr);
    assert(submit(transfer_queue, 0, nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(begin(recorded, &begin_info) == VK_SUCCESS);
    const VkBufferCopy overflowing{4080, 32, 32};
    copy(recorded, source_buffer, destination_buffer, 1, &overflowing);
    assert(end(recorded) == VK_ERROR_INITIALIZATION_FAILED &&
        submit(transfer_queue, 1, &submit_info, VK_NULL_HANDLE) ==
            VK_ERROR_INITIALIZATION_FAILED);
    /* Without RESET_COMMAND_BUFFER_BIT, the failed recording is not initial
     * and vkBeginCommandBuffer cannot implicitly reset it. */
    assert(begin(recorded, &begin_info) == VK_ERROR_INITIALIZATION_FAILED);
    // Invalid individual-reset usage is rejected; whole-pool reset is valid.
    assert(reset_buffer(recorded,0)==VK_ERROR_UNKNOWN);
    const auto reset_trace=trace;
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS && trace==reset_trace);
    assert(begin(recorded,&begin_info)==VK_SUCCESS);
    const VkBufferCopy abandoned{16,32,17};
    copy(recorded,source_buffer,destination_buffer,1,&abandoned);
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS);
    assert(begin(recorded,&begin_info)==VK_SUCCESS && end(recorded)==VK_SUCCESS);
    const auto pool_empty_trace=trace;
    assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_SUCCESS && trace==pool_empty_trace);
    assert(reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    assert(begin(recorded,&begin_info)==VK_SUCCESS);
    copy(recorded,source_buffer,destination_buffer,1,&abandoned);
    assert(reset_pool(transfer_device,pool,VkCommandPoolResetFlags(2))==VK_ERROR_UNKNOWN);
    assert(end(recorded)==VK_SUCCESS); // rejected flags preserve the recording
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS && trace==reset_trace);
    destroy_pool(transfer_device, pool, nullptr);
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool = VK_NULL_HANDLE;
    assert(create_pool(transfer_device, &pool_info, nullptr, &pool) == VK_SUCCESS && pool);
    assert(reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    command_info.commandPool = pool;
    recorded = VK_NULL_HANDLE;
    assert(allocate_commands(transfer_device, &command_info, &recorded) == VK_SUCCESS &&
        recorded && valid_loader_magic_value(recorded));
    // Preserve dispatch data that a Vulkan loader installs after allocation.
    auto *loader_prefix=reinterpret_cast<VK_LOADER_DATA *>(recorded);
    const VK_LOADER_DATA initial_prefix=*loader_prefix;
    loader_prefix->loaderData=reinterpret_cast<void *>(uintptr_t(0x12345678));
    const VK_LOADER_DATA dispatch_prefix=*loader_prefix;
    assert(reset_buffer(recorded,VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    assert(!std::memcmp(loader_prefix,&dispatch_prefix,sizeof(dispatch_prefix)));
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS && !std::memcmp(loader_prefix,&dispatch_prefix,sizeof(dispatch_prefix)));
    *loader_prefix=initial_prefix;
    assert(valid_loader_magic_value(recorded));
    simulate_ranged_copy = true;
    for (UINT pass = 0; pass < 2; ++pass) {
        const VkBufferCopy region{pass ? 128u : 16u, pass ? 256u : 32u,
            pass ? 29u : 17u};
        expected_source_offset = static_cast<UINT>(region.srcOffset);
        expected_destination_offset = static_cast<UINT>(region.dstOffset);
        expected_copy_bytes = static_cast<UINT>(region.size);
        assert(begin(recorded, &begin_info) == VK_SUCCESS);
        // Reset-capable pools permit rerecording executable/invalid buffers,
        // not a second Begin while a recording is already open.
        assert(begin(recorded, &begin_info) == VK_ERROR_INITIALIZATION_FAILED);
        copy(recorded, source_buffer, destination_buffer, 1, &region);
        if(!pass) {
            assert(reset_buffer(recorded,0)==VK_SUCCESS);
            assert(begin(recorded,&begin_info)==VK_SUCCESS && end(recorded)==VK_SUCCESS);
    const auto buffer_empty_trace=trace;
    assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_SUCCESS && trace==buffer_empty_trace);
            assert(reset_buffer(recorded,VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
            assert(begin(recorded,&begin_info)==VK_SUCCESS);
            copy(recorded,source_buffer,destination_buffer,1,&region);
        }
        // A rejected Begin must not erase the already recorded copy.
        assert(begin(recorded, &begin_info) == VK_ERROR_INITIALIZATION_FAILED);
        assert(end(recorded)==VK_SUCCESS);
        assert(reset_buffer(recorded,VkCommandBufferResetFlags(2))==VK_ERROR_UNKNOWN);
        VkSubmitInfo grouped[3]{};for(auto &batch:grouped)batch.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
        grouped[1]=submit_info;
        assert(submit(transfer_queue,3,grouped,VK_NULL_HANDLE)==VK_SUCCESS);
        const auto completed_trace = trace;
        assert(wait_queue(transfer_queue) == VK_SUCCESS && wait_device(transfer_device) == VK_SUCCESS &&
            wait_queue(transfer_queue) == VK_SUCCESS && trace == completed_trace);
        const BYTE saved_source=source_bytes[region.srcOffset];source_bytes[region.srcOffset]^=0x5a;
        assert(begin(recorded,&begin_info)==VK_SUCCESS&&end(recorded)==VK_SUCCESS);
        assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_SUCCESS&&trace==completed_trace);
        assert(destination_bytes[region.dstOffset]==saved_source); // no stale copy replay
        source_bytes[region.srcOffset]=saved_source;
        assert((pass ? reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT) : reset_buffer(recorded,0))==VK_SUCCESS);
        assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_ERROR_INITIALIZATION_FAILED && trace==completed_trace);


    }
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i) {
        const auto expected = i >= 32 && i < 49 ? osvgpu_probe_pattern(16 + i - 32) :
            i >= 256 && i < 285 ? osvgpu_probe_pattern(128 + i - 256) :
            static_cast<unsigned char>(~osvgpu_probe_pattern(i));
        assert(destination_bytes[i] == expected);
    }
    std::puts("PASS public pool/buffer resets: initial/recording/executable/invalid states, release hints, loader dispatch and byte-verified rerecording");
    simulate_ranged_copy = false;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    destroy_pool(transfer_device, pool, nullptr);
    destroy_device_api(transfer_device, nullptr);
    assert(trace == "AQDCSTRFRFRFtscda");

    // Backend render, signal and completion-timeout failures must never turn
    // into successful idle returns or permit later work on the lost device.
    for (unsigned failure = 0; failure < 3; ++failure) {
        trace.clear();
        VkDevice lost_device{};
        assert(create_device_api(physical, &device_info, nullptr, &lost_device) == VK_SUCCESS);
        const auto lost_create_fence = reinterpret_cast<PFN_vkCreateFence>(
            gdpa(lost_device, "vkCreateFence"));
        const auto lost_get_fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(
            gdpa(lost_device, "vkGetFenceStatus"));
        const auto lost_wait_fences = reinterpret_cast<PFN_vkWaitForFences>(
            gdpa(lost_device, "vkWaitForFences"));
        const auto lost_create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(
            gdpa(lost_device, "vkCreateSemaphore"));
        const auto lost_create_event = reinterpret_cast<PFN_vkCreateEvent>(
            gdpa(lost_device, "vkCreateEvent"));
        const auto lost_destroy_event = reinterpret_cast<PFN_vkDestroyEvent>(
            gdpa(lost_device, "vkDestroyEvent"));
        const auto lost_get_event_status = reinterpret_cast<PFN_vkGetEventStatus>(
            gdpa(lost_device, "vkGetEventStatus"));
        const auto lost_set_event = reinterpret_cast<PFN_vkSetEvent>(
            gdpa(lost_device, "vkSetEvent"));
        const auto lost_reset_event = reinterpret_cast<PFN_vkResetEvent>(
            gdpa(lost_device, "vkResetEvent"));
        const auto lost_destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(
            gdpa(lost_device, "vkDestroyFence"));
        const auto lost_destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(
            gdpa(lost_device, "vkDestroySemaphore"));
        VkFenceCreateInfo lost_fence_info{};
        lost_fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence lost_fence{};
        assert(lost_create_fence(lost_device, &lost_fence_info, nullptr, &lost_fence) == VK_SUCCESS);
        VkEventCreateInfo lost_event_info{};
        lost_event_info.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
        VkEvent lost_event{};
        assert(lost_create_event(lost_device, &lost_event_info, nullptr, &lost_event) ==
            VK_SUCCESS && lost_get_event_status(lost_device, lost_event) == VK_EVENT_RESET);
        VkSemaphoreCreateInfo lost_semaphore_info{};
        lost_semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkSemaphore lost_semaphore{};
        assert(lost_create_semaphore(lost_device, &lost_semaphore_info, nullptr,
            &lost_semaphore) == VK_SUCCESS);
        auto *lost_source = static_cast<unsigned char *>(VirtualAlloc(nullptr,
            osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        auto *lost_destination = static_cast<unsigned char *>(VirtualAlloc(nullptr,
            osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        assert(lost_source && lost_destination);
        std::memset(lost_source, 0x35, osvgpu_probe_buffer_bytes);
        std::memset(lost_destination, 0xca, osvgpu_probe_buffer_bytes);
        VkBuffer lost_buffers[2]{};
        assert(osvgpu_vulkan_fixture_attach_buffers(lost_device, lost_source,
            lost_destination, &lost_buffers[0], &lost_buffers[1]) == STATUS_SUCCESS);
        VkQueue lost_queue{};
        get_queue_instance(lost_device, 0, 0, &lost_queue);
        VkCommandPool lost_pool{};
        assert(create_pool(lost_device, &pool_info, nullptr, &lost_pool) == VK_SUCCESS);
        command_info.commandPool = lost_pool;
        VkCommandBuffer lost_command{};
        assert(allocate_commands(lost_device, &command_info, &lost_command) == VK_SUCCESS);
        assert(begin(lost_command, &begin_info) == VK_SUCCESS);
        const VkBufferCopy full_copy{0, 0, osvgpu_probe_buffer_bytes};
        copy(lost_command, lost_buffers[0], lost_buffers[1], 1, &full_copy);
        assert(end(lost_command) == VK_SUCCESS);
        submit_info.pCommandBuffers = &lost_command;
        submit_info.signalSemaphoreCount = 1;
        submit_info.pSignalSemaphores = &lost_semaphore;
        fail = failure == 0 ? 'R' : failure == 1 ? 'F' : 0;
        skip_signal = failure == 2;
        HANDLE lost_entered = CreateEvent(nullptr, TRUE, FALSE, nullptr);
        assert(lost_entered);
        fence_wait_args lost_waiter{lost_wait_fences, lost_device, lost_fence, VK_ERROR_UNKNOWN};
        HANDLE lost_waiter_thread = start_fence_wait(&lost_waiter, lost_entered);
        assert(submit(lost_queue, 1, &submit_info, lost_fence) == VK_ERROR_DEVICE_LOST);
        finish_fence_wait(lost_waiter_thread, lost_entered, &lost_waiter, VK_ERROR_DEVICE_LOST);
        fail = 0;
        skip_signal = false;
        const auto failed_trace = trace;
        assert(lost_get_fence_status(lost_device, lost_fence) == VK_ERROR_DEVICE_LOST &&
            lost_get_event_status(lost_device, lost_event) == VK_ERROR_DEVICE_LOST &&
            lost_set_event(lost_device, lost_event) == VK_SUCCESS &&
            lost_reset_event(lost_device, lost_event) == VK_SUCCESS &&
            lost_get_event_status(lost_device, lost_event) == VK_ERROR_DEVICE_LOST &&
            lost_wait_fences(lost_device, 1, &lost_fence, VK_TRUE, 0) == VK_ERROR_DEVICE_LOST &&
            wait_queue(lost_queue) == VK_ERROR_DEVICE_LOST &&
            wait_device(lost_device) == VK_ERROR_DEVICE_LOST &&
            submit(lost_queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST &&
            submit(lost_queue, 0, nullptr, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST &&
            trace == failed_trace);
        destroy_pool(lost_device, lost_pool, nullptr);
        lost_destroy_event(lost_device, lost_event, nullptr);
        lost_destroy_semaphore(lost_device, lost_semaphore, nullptr);
        lost_destroy_fence(lost_device, lost_fence, nullptr);
        destroy_device_api(lost_device, nullptr);
        check_backing(0, MEM_FREE);
        check_backing(1, MEM_FREE);
    }
    std::puts("PASS public queue/device idle before and after byte-verified submissions; sticky render/signal/timeout device loss");
    test_free_command_arrays(gdpa,create_device_api,destroy_device_api,physical,device_info);

    short_context = true;
    fail = 'c';
    trace.clear();
    VkDevice rejected{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &rejected) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected && trace == "AQDCc" &&
        device_memory.allocated == 4 && device_memory.freed == 4);
    short_context = false;
    fail = 0;
    trace.clear();
    VkDevice recovered{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &recovered) == VK_SUCCESS &&
        recovered && trace == "cdaAQDC");
    destroy_device_api(recovered, nullptr);
    assert(device_memory.allocated == 5 && device_memory.freed == 5 &&
        trace == "cdaAQDCcda");
    const LUID other_luid{luid.LowPart, luid.HighPart + 1};
    const auto run = [&](NTSTATUS expected, const char *order) {
        trace.clear();
        backing_pages[0] = backing_pages[1] = nullptr;
        assert(probe(instance, luid) == expected && trace == order);
    };
    const auto retry = [&](NTSTATUS expected, const char *order) {
        trace.clear();
        assert(probe(instance, other_luid) == expected && trace == order);
    };

    run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    disable_copy = true;
    run(STATUS_NOT_SUPPORTED, "AQa");
    disable_copy = false;
    short_context = true;
    run(STATUS_NOT_SUPPORTED, "AQDCcda");
    short_context = false;
    for (UINT slots : {0u, 1u}) {
        allocation_slots = slots;
        run(STATUS_NOT_SUPPORTED, "AQDCcda");
    }
    allocation_slots = 2;
    run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
    fail = 'R';
    run(STATUS_ACCESS_DENIED, "AQDCSTRtscda");
    fail = 'F';
    run(STATUS_NOT_SUPPORTED, "AQDCSTRFtscda");
    fail = 0;
    skip_signal = true;
    busy_destination = true;
    run(STATUS_IO_TIMEOUT, "AQDCSTRFtsc");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    busy_destination = false;
    retry(STATUS_RETRY, "tda");
    check_backing(1, MEM_FREE);
    skip_signal = false;
    fail = 'L';
    run(STATUS_ACCESS_DENIED, "AQDCSTRFLtscda");
    bad_readback = true;
    fail = 'U';
    run(STATUS_DATA_ERROR, "AQDCSTRFLU");
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    destroy(instance, nullptr);
    assert(create(&create_info, nullptr, &instance) == VK_SUCCESS);
    retry(STATUS_DEVICE_BUSY, "U");
    fail = 0;
    retry(STATUS_RETRY, "Utscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    bad_readback = false;
    fixture_multi_adapter = true;
    discovery_checkpoint("bounded-error backend registration begins");
    fixture_discovery_failure_index = 1;
    fixture_discovery_adapter_calls = 0;
    VkInstance failed_enumeration_instance{};
    assert(create(&create_info, nullptr, &failed_enumeration_instance) == VK_SUCCESS);
    set_backend(failed_enumeration_instance, &fixture_discovery_backend);
    discovery_checkpoint("bounded-error generic enumeration begins");
    const auto failed_enumeration_proc = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(failed_enumeration_instance, "vkEnumeratePhysicalDevices"));
    uint32_t failed_enumeration_count = 9;
    assert(failed_enumeration_proc &&
        failed_enumeration_proc(failed_enumeration_instance, &failed_enumeration_count, nullptr) ==
            VK_ERROR_INITIALIZATION_FAILED && failed_enumeration_count == 0 &&
        fixture_discovery_adapter_calls == 2);
    discovery_checkpoint("bounded-error generic enumeration complete");
    destroy(failed_enumeration_instance, nullptr);
    fixture_discovery_failure_index = ~uint32_t(0);

    // A failed refresh must preserve the last committed adapter while leaving
    // newly accepted LUIDs tentative until a complete retry commits them.
    VkInstance committed_instance{};
    fixture_multi_adapter = false;
    assert(create(&create_info, nullptr, &committed_instance) == VK_SUCCESS);
    set_backend(committed_instance, &fixture_discovery_backend);
    const auto transaction_enum = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(committed_instance, "vkEnumeratePhysicalDevices"));
    const auto transaction_luid_enum = reinterpret_cast<enumerate_luid_fn>(
        gipa(nullptr, "vk_icdEnumerateAdapterPhysicalDevices"));
    assert(transaction_enum && transaction_luid_enum);
    uint32_t transaction_count = 0;
    assert(transaction_enum(committed_instance, &transaction_count, nullptr) == VK_SUCCESS &&
        transaction_count == 1);
    VkPhysicalDevice committed_first{};
    transaction_count = 1;
    assert(transaction_enum(committed_instance, &transaction_count, &committed_first) ==
        VK_SUCCESS && transaction_count == 1);
    const uint32_t probes_before_failed_refresh = fixture_discovery_probe_calls;
    fixture_multi_adapter = true;
    fixture_discovery_failure_index = 12; // second LUID accepted, then backend fails.
    transaction_count = 7;
    assert(transaction_enum(committed_instance, &transaction_count, nullptr) ==
        VK_ERROR_INITIALIZATION_FAILED && transaction_count == 0);
    assert(gipa(committed_instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
    fixture_discovery_failure_index = ~uint32_t(0);
    fixture_fail_second_probe = true;
    transaction_count = 0;
    assert(transaction_enum(committed_instance, &transaction_count, nullptr) == VK_SUCCESS &&
        transaction_count == 1 && fixture_discovery_probe_calls > probes_before_failed_refresh);
    VkPhysicalDevice retry_first{};
    transaction_count = 1;
    assert(transaction_enum(committed_instance, &transaction_count, &retry_first) == VK_SUCCESS &&
        transaction_count == 1 && retry_first == committed_first);
    transaction_count = 9;
    assert(transaction_luid_enum(committed_instance, second_luid, &transaction_count, nullptr) ==
        VK_SUCCESS && transaction_count == 0);
    fixture_fail_second_probe = false;
    destroy(committed_instance, nullptr);

    // A failed first scan must not make a tentative handle or tooling command
    // visible. On retry the first probe fails and the independent second LUID
    // is committed; the tentative first handle is not reused as qualified.
    VkInstance tentative_instance{};
    assert(create(&create_info, nullptr, &tentative_instance) == VK_SUCCESS);
    set_backend(tentative_instance, &fixture_discovery_backend);
    const auto tentative_enum = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(tentative_instance, "vkEnumeratePhysicalDevices"));
    assert(tentative_enum &&
        !gipa(tentative_instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
    fixture_multi_adapter = true;
    fixture_discovery_failure_index = 1; // first candidate accepted, then scan fails.
    transaction_count = 5;
    assert(tentative_enum(tentative_instance, &transaction_count, nullptr) ==
        VK_ERROR_INITIALIZATION_FAILED && transaction_count == 0 &&
        !gipa(tentative_instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
    fixture_discovery_failure_index = ~uint32_t(0);
    fixture_fail_first_probe = true;
    transaction_count = 0;
    assert(tentative_enum(tentative_instance, &transaction_count, nullptr) == VK_SUCCESS &&
        transaction_count == 1 && gipa(tentative_instance,
            "vkGetPhysicalDeviceToolPropertiesEXT"));
    transaction_count = 4;
    assert(transaction_luid_enum(tentative_instance, luid, &transaction_count, nullptr) ==
        VK_SUCCESS && transaction_count == 0);
    transaction_count = 4;
    assert(transaction_luid_enum(tentative_instance, second_luid, &transaction_count, nullptr) ==
        VK_SUCCESS && transaction_count == 1);
    fixture_fail_first_probe = false;
    transaction_count = 0;
    assert(tentative_enum(tentative_instance, &transaction_count, nullptr) == VK_SUCCESS &&
        transaction_count == 2);
    destroy(tentative_instance, nullptr);
    fixture_multi_adapter = true;

    VkInstance concurrent_instance{};
    assert(create(&create_info, nullptr, &concurrent_instance) == VK_SUCCESS);
    discovery_checkpoint("concurrent backend registration begins");
    set_backend(concurrent_instance, &fixture_discovery_backend);
    discovery_checkpoint("concurrent backend registration complete");
    const auto concurrent_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(module, "vk_icdGetInstanceProcAddr")));
    discovery_thread_args concurrent[3]{};
    for (auto &args : concurrent) {
        args.instance = concurrent_instance;
        args.enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
            concurrent_gipa(concurrent_instance, "vkEnumeratePhysicalDevices"));
        args.groups = reinterpret_cast<PFN_vkEnumeratePhysicalDeviceGroupsKHR>(
            concurrent_gipa(concurrent_instance, "vkEnumeratePhysicalDeviceGroupsKHR"));
        args.enumerate_luid = reinterpret_cast<enumerate_luid_fn>(
            concurrent_gipa(nullptr, "vk_icdEnumerateAdapterPhysicalDevices"));
        assert(args.enumerate && args.groups && args.enumerate_luid);
    }
    discovery_checkpoint("worker creation begins");
    HANDLE workers[3] = {
        CreateThread(nullptr, 0, enumerate_generic_thread, &concurrent[0], 0, nullptr),
        CreateThread(nullptr, 0, enumerate_groups_thread, &concurrent[1], 0, nullptr),
        CreateThread(nullptr, 0, enumerate_luid_thread, &concurrent[2], 0, nullptr)};
    discovery_checkpoint("worker creation complete");
    assert(workers[0] && workers[1] && workers[2]);
    assert(WaitForMultipleObjects(3, workers, TRUE, INFINITE) == WAIT_OBJECT_0);
    for (HANDLE worker : workers) CloseHandle(worker);
    std::fprintf(stderr, "DISCOVERY CONCURRENCY: failed=%ld/%ld/%ld generic=%p,%p groups=%p,%p LUID=%p\n",
        concurrent[0].failed, concurrent[1].failed, concurrent[2].failed,
        static_cast<void *>(concurrent[0].handles[0]),
        static_cast<void *>(concurrent[0].handles[1]),
        static_cast<void *>(concurrent[1].handles[0]),
        static_cast<void *>(concurrent[1].handles[1]),
        static_cast<void *>(concurrent[2].handles[0]));
    std::fflush(stderr);
    const bool luid_matches_generic = concurrent[2].handles[0] == concurrent[0].handles[0] ||
        concurrent[2].handles[0] == concurrent[0].handles[1];
    assert(!concurrent[0].failed && !concurrent[1].failed && !concurrent[2].failed &&
        concurrent[0].handles[0] && concurrent[0].handles[1] &&
        concurrent[0].handles[0] != concurrent[0].handles[1] &&
        concurrent[0].handles[0] == concurrent[1].handles[0] &&
        concurrent[0].handles[1] == concurrent[1].handles[1] && luid_matches_generic);
    destroy(concurrent_instance, nullptr);

    discovery_allocator_state allocation_state{};
    VkAllocationCallbacks discovery_callbacks{};
    discovery_callbacks.pUserData = &allocation_state;
    discovery_callbacks.pfnAllocation = discovery_allocate;
    discovery_callbacks.pfnReallocation = discovery_reallocate;
    discovery_callbacks.pfnFree = discovery_free;
    VkInstance allocation_instance{};
    assert(create(&create_info, &discovery_callbacks, &allocation_instance) == VK_SUCCESS);
    set_backend(allocation_instance, &fixture_discovery_backend);
    const auto allocation_enum = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        concurrent_gipa(allocation_instance, "vkEnumeratePhysicalDevices"));
    uint32_t allocation_count = 9;
    allocation_state.fail_at = 2; // Pointer-cache allocation.
    assert(allocation_enum(allocation_instance, &allocation_count, nullptr) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && allocation_count == 0);
    allocation_state.fail_at = 4; // Stable physical-handle allocation.
    assert(allocation_enum(allocation_instance, &allocation_count, nullptr) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && allocation_count == 0);
    allocation_state.fail_at = 0;
    assert(allocation_enum(allocation_instance, &allocation_count, nullptr) == VK_SUCCESS &&
        allocation_count == 2);
    destroy(allocation_instance, &discovery_callbacks);
    assert(allocation_state.allocations == 7 && allocation_state.frees == 5);

    // Failed scans must release both the tentative handle and any cache array
    // growth, so unique candidates across retries cannot accumulate.
    discovery_allocator_state rollback_state{};
    VkAllocationCallbacks rollback_callbacks{};
    rollback_callbacks.pUserData = &rollback_state;
    rollback_callbacks.pfnAllocation = discovery_allocate;
    rollback_callbacks.pfnReallocation = discovery_reallocate;
    rollback_callbacks.pfnFree = discovery_free;
    VkInstance rollback_instance{};
    assert(create(&create_info, &rollback_callbacks, &rollback_instance) == VK_SUCCESS);
    set_backend(rollback_instance, &fixture_discovery_backend);
    const auto rollback_enum = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        concurrent_gipa(rollback_instance, "vkEnumeratePhysicalDevices"));
    assert(rollback_enum);
    fixture_distinct_discovery_luids = true;
    fixture_fail_after_distinct_luid = true;
    fixture_distinct_discovery_luid_index = 0;
    fixture_distinct_discovery_success_luid = 0;
    const uint32_t rollback_probes_before = fixture_discovery_probe_calls;
    constexpr uint32_t failed_distinct_scans = 8;
    discovery_checkpoint("allocator rollback repeated-failure suite begins");
    for (uint32_t retry = 0; retry < failed_distinct_scans; ++retry) {
        uint32_t rollback_count = 5;
        assert(rollback_enum(rollback_instance, &rollback_count, nullptr) ==
            VK_ERROR_INITIALIZATION_FAILED && rollback_count == 0);
        assert(rollback_state.allocations == 1 + 2 * (retry + 1) &&
            rollback_state.frees == 2 * (retry + 1) &&
            rollback_state.allocations - rollback_state.frees == 1 &&
            fixture_discovery_probe_calls == rollback_probes_before + retry + 1);
    }
    fixture_distinct_discovery_success_luid =
        0x70000000u + fixture_distinct_discovery_luid_index++;
    fixture_fail_after_distinct_luid = false;
    uint32_t rollback_count = 0;
    assert(rollback_enum(rollback_instance, &rollback_count, nullptr) == VK_SUCCESS &&
        rollback_count == 1 &&
        fixture_discovery_probe_calls == rollback_probes_before + failed_distinct_scans + 1);
    assert(fixture_distinct_discovery_luid_index == failed_distinct_scans + 1);
    assert(gipa(rollback_instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
    VkPhysicalDevice rollback_device{};
    rollback_count = 1;
    assert(rollback_enum(rollback_instance, &rollback_count, &rollback_device) == VK_SUCCESS &&
        rollback_count == 1 && rollback_device && valid_loader_magic_value(rollback_device));
    VkPhysicalDevice rollback_device_again{};
    rollback_count = 1;
    assert(rollback_enum(rollback_instance, &rollback_count, &rollback_device_again) ==
        VK_SUCCESS && rollback_count == 1 && rollback_device_again == rollback_device);
    destroy(rollback_instance, &rollback_callbacks);
    assert(rollback_state.allocations == 2 * (failed_distinct_scans + 1) + 1 &&
        rollback_state.frees == rollback_state.allocations);
    fixture_distinct_discovery_luids = false;
    fixture_fail_after_distinct_luid = false;
    discovery_checkpoint("allocator rollback repeated-failure suite complete");

    VkInstance multi_instance{};
    assert(create(&create_info, nullptr, &multi_instance) == VK_SUCCESS);
    set_backend(multi_instance, &fixture_discovery_backend);
    const auto multi_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(module, "vk_icdGetInstanceProcAddr")));
    const auto multi_enum = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        multi_gipa(multi_instance, "vkEnumeratePhysicalDevices"));
    const auto multi_adapter_enum = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
        multi_gipa(nullptr, "vk_icdEnumerateAdapterPhysicalDevices"));
    const auto multi_groups = reinterpret_cast<PFN_vkEnumeratePhysicalDeviceGroupsKHR>(
        multi_gipa(multi_instance, "vkEnumeratePhysicalDeviceGroupsKHR"));
    assert(multi_enum && multi_adapter_enum && multi_groups);
    uint32_t discovered_count = 0;
    assert(multi_enum(multi_instance, &discovered_count, nullptr) == VK_SUCCESS &&
        discovered_count == 2);
    discovered_count = 0;
    assert(multi_adapter_enum(multi_instance, second_luid, &discovered_count, nullptr) ==
        VK_SUCCESS && discovered_count == 1);
    VkPhysicalDevice bounded_devices[2] = {
        reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x9876)),
        reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x8765))};
    discovered_count = 0;
    assert(multi_enum(multi_instance, &discovered_count, bounded_devices) == VK_INCOMPLETE &&
        discovered_count == 0 &&
        bounded_devices[0] == reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x9876)) &&
        bounded_devices[1] == reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x8765)));
    discovered_count = 1;
    assert(multi_enum(multi_instance, &discovered_count, bounded_devices) == VK_INCOMPLETE &&
        discovered_count == 1 && bounded_devices[0] &&
        bounded_devices[0] != reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x9876)) &&
        bounded_devices[1] == reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x8765)));
    VkPhysicalDevice discovered[2]{};
    discovered_count = 2;
    assert(multi_enum(multi_instance, &discovered_count, discovered) == VK_SUCCESS &&
        discovered_count == 2 && discovered[0] != discovered[1]);
    VkPhysicalDevice discovered_again[2]{};
    discovered_count = 2;
    assert(multi_enum(multi_instance, &discovered_count, discovered_again) == VK_SUCCESS &&
        discovered_count == 2 && discovered_again[0] == discovered[0] &&
        discovered_again[1] == discovered[1]);
    VkPhysicalDevice by_luid{};
    discovered_count = 1;
    assert(multi_adapter_enum(multi_instance, second_luid, &discovered_count, &by_luid) ==
        VK_SUCCESS && discovered_count == 1 && by_luid == discovered[1]);
    VkPhysicalDeviceGroupProperties discovered_groups[2]{};
    uint32_t discovered_group_count = 0;
    discovered_group_count = 0;
    assert(multi_groups(multi_instance, &discovered_group_count, nullptr) == VK_SUCCESS &&
        discovered_group_count == 2);
    for (auto &entry : discovered_groups)
        entry.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    discovered_groups[1].physicalDeviceCount = 77;
    discovered_group_count = 1;
    assert(multi_groups(multi_instance, &discovered_group_count, discovered_groups) ==
        VK_INCOMPLETE && discovered_group_count == 1 &&
        discovered_groups[1].physicalDeviceCount == 77);
    discovered_group_count = 2;
    assert(multi_groups(multi_instance, &discovered_group_count, discovered_groups) == VK_SUCCESS &&
        discovered_group_count == 2 && discovered_groups[0].physicalDeviceCount == 1 &&
        discovered_groups[0].physicalDevices[0] == discovered[0] &&
        discovered_groups[1].physicalDevices[0] == discovered[1]);

    const uint32_t probes_before_removal = fixture_discovery_probe_calls;
    fixture_hide_second_adapter = true;
    discovered_count = 0;
    assert(multi_enum(multi_instance, &discovered_count, nullptr) == VK_SUCCESS &&
        discovered_count == 1);
    VkPhysicalDevice active_device{};
    discovered_count = 1;
    assert(multi_enum(multi_instance, &discovered_count, &active_device) == VK_SUCCESS &&
        discovered_count == 1 && active_device == discovered[0]);
    discovered_count = 9;
    assert(multi_adapter_enum(multi_instance, second_luid, &discovered_count, nullptr) ==
        VK_SUCCESS && discovered_count == 0);
    VkPhysicalDeviceGroupProperties active_group{};
    active_group.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    discovered_group_count = 1;
    assert(multi_groups(multi_instance, &discovered_group_count, &active_group) == VK_SUCCESS &&
        discovered_group_count == 1 && active_group.physicalDeviceCount == 1 &&
        active_group.physicalDevices[0] == discovered[0]);
    assert(fixture_discovery_probe_calls == probes_before_removal);
    fixture_hide_second_adapter = false;
    discovered_count = 0;
    assert(multi_enum(multi_instance, &discovered_count, nullptr) == VK_SUCCESS &&
        discovered_count == 2);
    VkPhysicalDevice reappeared[2]{};
    discovered_count = 2;
    assert(multi_enum(multi_instance, &discovered_count, reappeared) == VK_SUCCESS &&
        discovered_count == 2 && reappeared[0] == discovered[0] &&
        reappeared[1] == discovered[1] &&
        fixture_discovery_probe_calls == probes_before_removal + 1);
    fixture_fail_second_probe = true;
    VkInstance failed_probe_instance{};
    assert(create(&create_info, nullptr, &failed_probe_instance) == VK_SUCCESS);
    set_backend(failed_probe_instance, &fixture_discovery_backend);
    discovered_count = 0;
    assert(multi_enum(failed_probe_instance, &discovered_count, nullptr) == VK_SUCCESS &&
        discovered_count == 1);
    fixture_fail_second_probe = false;
    destroy(failed_probe_instance, nullptr);
    VkInstance other_instance{};
    assert(create(&create_info, nullptr, &other_instance) == VK_SUCCESS);
    set_backend(other_instance, &fixture_discovery_backend);
    discovered_count = 0;
    assert(multi_enum(other_instance, &discovered_count, nullptr) == VK_SUCCESS &&
        discovered_count == 2);
    VkPhysicalDevice other_devices[2]{};
    discovered_count = 2;
    assert(multi_enum(other_instance, &discovered_count, other_devices) == VK_SUCCESS &&
        other_devices[0] != discovered[0] && other_devices[1] != discovered[1]);
    destroy(multi_instance, nullptr);
    discovered_count = 0;
    assert(multi_enum(other_instance, &discovered_count, nullptr) == VK_SUCCESS &&
        discovered_count == 2);
    destroy(other_instance, nullptr);
    fixture_multi_adapter = false;
    fail = 'A';
    run(STATUS_ACCESS_DENIED, "A");
    fail = 'Q';
    run(STATUS_ACCESS_DENIED, "AQa");
    fail = 'D';
    run(STATUS_ACCESS_DENIED, "AQDa");
    fail = 'C';
    run(STATUS_ACCESS_DENIED, "AQDCda");
    fail = 'S';
    run(STATUS_ACCESS_DENIED, "AQDCScda");
    check_backing(0, MEM_FREE);
    fail = 'T';
    run(STATUS_ACCESS_DENIED, "AQDCSTscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);

    // Fail allocation, device and adapter teardown as each becomes eligible.
    fail = 't';
    fail_cleanup = true;
    run(STATUS_DEVICE_BUSY, "AQDCSTRFLUtsc");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    destroy(instance, nullptr);
    assert(create(&create_info, nullptr, &instance) == VK_SUCCESS);
    retry(STATUS_DEVICE_BUSY, "t");
    check_backing(1, MEM_COMMIT);
    fail = 0;
    retry(STATUS_DEVICE_BUSY, "td");
    check_backing(1, MEM_FREE);
    fail_cleanup = false;
    fail = 'a';
    retry(STATUS_DEVICE_BUSY, "da");
    fail = 0;
    retry(STATUS_RETRY, "a");
    retry(STATUS_NOT_SUPPORTED, "");

    fail = 'c';
    run(STATUS_ACCESS_DENIED, "AQDCSTRFLUtsc");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    fail = 0;
    retry(STATUS_RETRY, "cda");
    wrong_identity = true;
    run(STATUS_NOT_SUPPORTED, "AQa");
    wrong_identity = false;
    missing_handle = 'A';
    run(STATUS_INVALID_HANDLE, "A");
    missing_handle = 'D';
    run(STATUS_INVALID_HANDLE, "AQDa");
    missing_handle = 'C';
    run(STATUS_INVALID_HANDLE, "AQDCda");
    missing_handle = 0;

    // A terminal result retires its token and allows independent work on the next call.
    for (const char step : std::string("tscda")) {
        invalid_teardown = step;
        run(STATUS_INVALID_HANDLE, "AQDCSTRFLUtscda");
        const bool retained_first = step == 's';
        const bool retained_second = step == 't';
        const void *retained = backing_pages[retained_second];
        check_backing(0, retained_first ? MEM_COMMIT : MEM_FREE);
        check_backing(1, retained_second ? MEM_COMMIT : MEM_FREE);
        destroy(instance, nullptr);
        assert(create(&create_info, nullptr, &instance) == VK_SUCCESS);
        retry(STATUS_NOT_SUPPORTED, "");
        invalid_teardown = 0;
        run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
        if (retained_first || retained_second) {
            assert(backing_pages[0] != retained && backing_pages[1] != retained);
            MEMORY_BASIC_INFORMATION memory{};
            assert(VirtualQuery(retained, &memory, sizeof(memory)) && memory.State == MEM_COMMIT);
        }
    }

    // A terminal allocation can coexist with a retryable sibling and parent cleanup.
    invalid_teardown = 't';
    fail = 's';
    fail_cleanup = true;
    run(STATUS_INVALID_HANDLE, "AQDCSTRFLUtsc");
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    retry(STATUS_DEVICE_BUSY, "s");
    fail = 0;
    retry(STATUS_DEVICE_BUSY, "sd");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    fail_cleanup = false;
    invalid_teardown = 'd';
    retry(STATUS_INVALID_HANDLE, "da");
    retry(STATUS_NOT_SUPPORTED, "");

    missing_handle = 'T';
    run(STATUS_INVALID_HANDLE, "AQDCSTscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    retry(STATUS_NOT_SUPPORTED, "");
    missing_handle = 0;
    invalid_teardown = 0;
    run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
    destroy(instance, nullptr);
    test_debug_report_discovery_fixture(gipa, set_backend);
    std::puts("WDDM probe render, ordered CPU readback, terminal teardown and retry recovery passed");
}
