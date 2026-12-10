// SPDX-License-Identifier: MIT
#define VK_NO_PROTOTYPES
#ifndef OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
#define OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP 0
#endif
#if defined(OSVGPU_WDDM_FIXTURE) && !OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
#define OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE 1
#endif
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_INTERNAL_VULKAN_GDI_PRESENT
#define OSVGPU_GDI_PRESENT 1
#endif
#define WIN32_NO_STATUS
#include <dxgi1_2.h>
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
#include <d3d11.h>
#endif
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <cfgmgr32.h>
#include <cwchar>
#include <ntstatus.h>
#include "osvgpu_vulkan_wddm.hpp"
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
#include "vulkan/win32_interop_calls.hpp"
#endif
#include "osvgpu/mip_layout.h"
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
#include "osvgpu/texture.h"
#endif
#include "osvgpu/wddm_compute_store_profile.h"
#define ICD_EXPORT __declspec(dllexport)
#if !defined(__x86_64__) && !defined(_M_X64)
#error "The Windows ICD is x64 only"
#endif
#else
// Build the shared ICD logic for loader replay on the host.
#define ICD_EXPORT __attribute__((visibility("default")))
#endif
#include <vulkan/vk_icd.h>

#include <algorithm>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <iterator>
#include <limits>
#include <cmath>
#include <new>
#include <type_traits>
#include "osvgpu/compiler.h"
#include "vulkan/dynamic_state.hpp"
#include "vulkan/host_objects.hpp"
#include "vulkan/debug_marker.hpp"
#include "vulkan/validation_cache.hpp"
#include "vulkan/pipeline_introspection.hpp"
#include "vulkan/raster_state.hpp"
#include "vulkan/subpasses.hpp"

#if defined(_WIN32) && !defined(OSVGPU_WDDM_FIXTURE)
/* Set OSVGPU_VULKAN_DEBUG to any value to have the driver name the check
 * that made device creation fail, on stderr and the debugger channel. */
static void osvgpu_icd_debug(const char *what, unsigned long value)
{
    static std::atomic<int> enabled{-1};
    int state = enabled.load(std::memory_order_relaxed);
    if (state < 0) {
        char probe[2];
        state = GetEnvironmentVariableA("OSVGPU_VULKAN_DEBUG", probe, sizeof(probe)) ||
            GetLastError() != ERROR_ENVVAR_NOT_FOUND ? 1 : 0;
        enabled.store(state, std::memory_order_relaxed);
    }
    if (!state) return;
    char line[160];
    size_t used = 0;
    for (const char *prefix = "osvgpu-vulkan: "; *prefix && used < sizeof(line) - 16; ++prefix)
        line[used++] = *prefix;
    for (; *what && used < sizeof(line) - 16; ++what)
        line[used++] = *what;
    line[used++] = ' ';
    line[used++] = '0';
    line[used++] = 'x';
    for (int shift = 28; shift >= 0; shift -= 4)
        line[used++] = "0123456789abcdef"[(value >> shift) & 15u];
    line[used++] = '\n';
    line[used] = 0;
    OutputDebugStringA(line);
    DWORD written = 0;
    const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    if (error && error != INVALID_HANDLE_VALUE)
        WriteFile(error, line, static_cast<DWORD>(used), &written, nullptr);
}
#else
static inline void osvgpu_icd_debug(const char *, unsigned long) {}
#endif

class osvgpu_recursive_mutex {
#ifdef _WIN32
    CRITICAL_SECTION mutex_;
#else
    std::recursive_mutex mutex_;
#endif
public:
    osvgpu_recursive_mutex()
    {
#ifdef _WIN32
        InitializeCriticalSection(&mutex_);
#endif
    }
    ~osvgpu_recursive_mutex()
    {
#ifdef _WIN32
        DeleteCriticalSection(&mutex_);
#endif
    }
    void lock()
    {
#ifdef _WIN32
        EnterCriticalSection(&mutex_);
#else
        mutex_.lock();
#endif
    }
    void unlock()
    {
#ifdef _WIN32
        LeaveCriticalSection(&mutex_);
#else
        mutex_.unlock();
#endif
    }
#ifdef _WIN32
    CRITICAL_SECTION *native_handle() { return &mutex_; }
#endif
};

// Zero-initialised reader/writer lock: message submission shares it so
// callbacks may run concurrently; messenger creation and destruction exclude
// them. Callbacks may not call Vulkan, so recursion cannot occur.
class osvgpu_shared_mutex {
#ifdef _WIN32
    SRWLOCK lock_ = SRWLOCK_INIT;
public:
    void lock() { AcquireSRWLockExclusive(&lock_); }
    void unlock() { ReleaseSRWLockExclusive(&lock_); }
    void lock_shared() { AcquireSRWLockShared(&lock_); }
    void unlock_shared() { ReleaseSRWLockShared(&lock_); }
#else
    std::mutex lock_;
public:
    void lock() { lock_.lock(); }
    void unlock() { lock_.unlock(); }
    void lock_shared() { lock_.lock(); }
    void unlock_shared() { lock_.unlock(); }
#endif
};

class osvgpu_condition_variable {
#ifdef _WIN32
    CONDITION_VARIABLE condition_;
#else
    std::condition_variable_any condition_;
#endif
public:
    osvgpu_condition_variable()
    {
#ifdef _WIN32
        InitializeConditionVariable(&condition_);
#endif
    }
    void wait(std::unique_lock<osvgpu_recursive_mutex> &guard)
    {
#ifdef _WIN32
        SleepConditionVariableCS(&condition_, guard.mutex()->native_handle(), INFINITE);
#else
        condition_.wait(guard);
#endif
    }
    void notify_all()
    {
#ifdef _WIN32
        WakeAllConditionVariable(&condition_);
#else
        condition_.notify_all();
#endif
    }
};

struct VkInstance_T;
struct VkDebugUtilsMessengerEXT_T;
struct VkInstanceDebugUtilsCallback_T;
struct VkDescriptorPool_T;
struct VkDebugReportCallbackEXT_T {
    VkDebugReportCallbackEXT_T *next;
    VkInstance_T *instance;
    VkAllocationCallbacks allocator;
    VkDebugReportFlagsEXT flags;
    PFN_vkDebugReportCallbackEXT callback;
    void *user_data;
    bool lifecycle;
    unsigned active;
    uint64_t id;
};
#include "vulkan/wsi_state.hpp"

struct VkPhysicalDevice_T {
    VK_LOADER_DATA loader;
    VkInstance_T *instance;
    std::atomic<bool> published;
    uint64_t seen_generation;
    uint64_t pending_generation;
    unsigned char device_uuid[VK_UUID_SIZE];
    unsigned char driver_uuid[VK_UUID_SIZE];
    bool stable_identity_valid;
#ifdef _WIN32
    LUID luid;
    D3DKMT_ADAPTERADDRESS pci_address;
    uint32_t pci_domain;
    bool has_pci_address;
#endif
};

struct VkInstance_T {
    VK_LOADER_DATA loader;
    VkAllocationCallbacks allocator;
    uint32_t api_version;
    VkDebugUtilsMessengerEXT_T *debug_utils_messengers;
    VkInstanceDebugUtilsCallback_T *instance_debug_utils_callbacks;
    bool debug_utils_enabled;
    osvgpu_shared_mutex debug_utils_lock; // guards debug_utils_messengers
    osvgpu_wsi_state wsi;
    bool properties2_enabled;
    bool device_group_creation_enabled;
    bool external_memory_capabilities_enabled;
    bool external_fence_capabilities_enabled;
    bool external_semaphore_capabilities_enabled;
    bool nv_external_memory_capabilities_enabled; // vulkan/external_memory_nv.inc
    std::atomic<bool> tooling_info_available;
    VkPhysicalDevice_T **physical_devices;
    uint32_t physical_count;
    uint32_t physical_capacity;
    uint32_t active_physical_count;
    uint64_t adapter_generation;
#ifdef _WIN32
    IDXGIFactory1 *factory;
    osvgpu_vulkan_discovery_backend discovery_backend;
    std::atomic<bool> has_discovery_backend;
    uint64_t factory_generation;
    uint64_t factory_scan_generation;
    SRWLOCK discovery_lock;
#endif
    bool debug_report_enabled;
    osvgpu_recursive_mutex debug_report_mutex;
    osvgpu_condition_variable debug_report_changed;
    VkDebugReportCallbackEXT_T *debug_report_callbacks;
    VkDebugReportCallbackEXT_T lifecycle_callback;
    uint64_t next_debug_report_id;
};
struct VkDebugUtilsMessengerEXT_T {
    VkInstance_T *owner;
    VkDebugUtilsMessengerEXT_T *next;
    VkDebugUtilsMessengerCreateInfoEXT create_info;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
};
struct VkInstanceDebugUtilsCallback_T {
    VkInstanceDebugUtilsCallback_T *next;
    VkDebugUtilsMessengerCreateInfoEXT create_info;
};

static void dispatch_debug_report_message(VkInstance, VkDebugReportFlagsEXT,
    VkDebugReportObjectTypeEXT, uint64_t, size_t, int32_t, const char *, const char *);
static void invoke_debug_report_callback(PFN_vkDebugReportCallbackEXT,
    VkDebugReportFlagsEXT, VkDebugReportObjectTypeEXT, uint64_t, size_t, int32_t,
    const char *, const char *, void *);

#if defined(OSVGPU_DEBUG_REPORT_FIXTURE)
static std::atomic<uint32_t> debug_report_fixture_callback_creations{0};
static std::atomic<uint32_t> debug_report_fixture_message_entries{0};
static std::atomic<uint32_t> debug_report_fixture_callback_invocations{0};
extern "C" ICD_EXPORT void osvgpu_vulkan_fixture_reset_debug_report_counters(void)
{
    debug_report_fixture_callback_creations.store(0);
    debug_report_fixture_message_entries.store(0);
    debug_report_fixture_callback_invocations.store(0);
}
extern "C" ICD_EXPORT void osvgpu_vulkan_fixture_get_debug_report_counters(
    uint32_t *creations, uint32_t *messages, uint32_t *invocations)
{
    if (creations) *creations = debug_report_fixture_callback_creations.load();
    if (messages) *messages = debug_report_fixture_message_entries.load();
    if (invocations) *invocations = debug_report_fixture_callback_invocations.load();
}
#endif


static bool owns_physical(VkPhysicalDevice physical)
{
    return physical && physical->published.load(std::memory_order_acquire) && physical->instance;
}

static bool physical_timestamps_enabled(VkPhysicalDevice physical); // vulkan/timestamp_query.inc
// vulkan/calibrated_timestamps.inc
static bool physical_calibrated_timestamps_supported(VkPhysicalDevice physical);
static PFN_vkVoidFunction calibrated_timestamps_command(const char *name, bool ext, bool khr);
static PFN_vkVoidFunction calibrated_timestamps_physical_proc(VkInstance instance,
    const char *name);
static PFN_vkVoidFunction calibrated_timestamps_instance_proc(VkInstance instance,
    const char *name);

/* The host half of calibration, kept independently testable with controlled
 * counter reads. VK_EXT/KHR_calibrated_timestamps itself, with the device
 * timer, is vulkan/calibrated_timestamps.inc. */
struct osvgpu_qpc_sample {
    uint64_t value;
    uint64_t frequency;
};

#ifdef _WIN32
[[maybe_unused]] static bool osvgpu_sample_qpc(osvgpu_qpc_sample &sample)
{
    LARGE_INTEGER frequency{}, counter{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 ||
        !QueryPerformanceCounter(&counter) || counter.QuadPart < 0)
        return false;
    sample.value = static_cast<uint64_t>(counter.QuadPart);
    sample.frequency = static_cast<uint64_t>(frequency.QuadPart);
    return true;
}
#endif

/* Bracket one host sample with QPC reads.  This is the Khronos-prescribed
 * deviation bound shape; the returned QPC value remains in counter ticks. */
[[maybe_unused]] static bool osvgpu_calibrate_qpc(uint64_t &timestamp, uint64_t &max_deviation_ns,
    bool (*sample)(osvgpu_qpc_sample &))
{
    if (!sample) return false;
    osvgpu_qpc_sample before{}, middle{}, after{};
    if (!sample(before) || !sample(middle) || !sample(after) ||
        !before.frequency || before.frequency != middle.frequency ||
        before.frequency != after.frequency || after.value < before.value ||
        middle.value < before.value || middle.value > after.value)
        return false;
    const uint64_t ticks = after.value - before.value;
    const uint64_t frequency = before.frequency;
    const uint64_t scale = UINT64_C(1000000000);
    const uint64_t whole = ticks / frequency;
    if (whole > std::numeric_limits<uint64_t>::max() / scale) return false;
    uint64_t result = whole * scale;
    // Compute (ticks % frequency) * scale / frequency without forming
    // the potentially overflowing product. Each step maintains remainder < frequency.
    const uint64_t fraction = ticks % frequency;
    uint64_t remainder = 0, quotient = 0;
    for (int bit = 29; bit >= 0; --bit) {
        quotient *= 2;
        if (remainder >= frequency - remainder) {
            remainder -= frequency - remainder;
            ++quotient;
        } else remainder += remainder;
        if (scale & (UINT64_C(1) << bit)) {
            if (remainder >= frequency - fraction) {
                remainder -= frequency - fraction;
                ++quotient;
            } else remainder += fraction;
        }
    }
    if (remainder) ++quotient;
    if (quotient > std::numeric_limits<uint64_t>::max() - result) return false;
    max_deviation_ns = result + quotient;
    if (!max_deviation_ns) max_deviation_ns = 1;
    timestamp = middle.value;
    return true;
}

#if defined(OSVGPU_WDDM_FIXTURE)
static osvgpu_qpc_sample osvgpu_qpc_fixture_samples[3];
static uint32_t osvgpu_qpc_fixture_count, osvgpu_qpc_fixture_cursor;
static bool osvgpu_qpc_fixture_read(osvgpu_qpc_sample &sample)
{
    if (osvgpu_qpc_fixture_cursor >= osvgpu_qpc_fixture_count) return false;
    sample = osvgpu_qpc_fixture_samples[osvgpu_qpc_fixture_cursor++];
    return true;
}
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_qpc_samples(
    const osvgpu_qpc_sample *samples, uint32_t count)
{
    osvgpu_qpc_fixture_count = samples && count <= 3 ? count : 0;
    osvgpu_qpc_fixture_cursor = 0;
    if (samples && osvgpu_qpc_fixture_count)
        std::memcpy(osvgpu_qpc_fixture_samples, samples,
            sizeof(osvgpu_qpc_sample) * osvgpu_qpc_fixture_count);
}
extern "C" ICD_EXPORT VkResult WINAPI osvgpu_vulkan_fixture_calibrate_qpc(
    uint64_t *timestamp, uint64_t *deviation)
{
    if (!timestamp || !deviation) return VK_ERROR_INITIALIZATION_FAILED;
    return osvgpu_calibrate_qpc(*timestamp, *deviation, osvgpu_qpc_fixture_read)
        ? VK_SUCCESS : VK_ERROR_UNKNOWN;
}
#endif

#ifdef _WIN32
struct discovery_lock_guard {
    SRWLOCK *lock;
    explicit discovery_lock_guard(SRWLOCK &value) : lock(&value)
    { AcquireSRWLockExclusive(lock); }
    ~discovery_lock_guard() { ReleaseSRWLockExclusive(lock); }
};
#endif

#if defined(_WIN32) && defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
// Optional, process-local qualification constraint. It cannot be changed after
// configuration or after any instance creation begins.
static SRWLOCK exact_luid_lock = SRWLOCK_INIT;
static bool exact_luid_configured = false;
static bool instance_creation_started = false;
static LUID exact_luid{};
extern "C" ICD_EXPORT BOOL WINAPI osvgpu_vulkan_configure_exact_luid(LUID luid)
{
    discovery_lock_guard guard(exact_luid_lock);
    if (exact_luid_configured || instance_creation_started) return FALSE;
    exact_luid = luid;
    exact_luid_configured = true;
    return TRUE;
}
static bool production_adapter_at(void *, uint32_t, LUID *, bool *, bool *);
static NTSTATUS production_probe(void *, LUID);
static bool production_identity(void *, LUID, unsigned char *, unsigned char *);
extern "C" NTSTATUS WINAPI osvgpu_vulkan_probe_wddm(VkInstance, LUID);
#endif

#ifdef _WIN32
struct VkDevice_T;
struct VkShaderModule_T;
struct VkBuffer_T;
struct VkBufferView_T;
struct VkImage_T;
struct VkDeviceMemory_T;
struct VkDebugUtilsLabelRecord_T;
struct osvgpu_descriptor_payload;
struct VkDescriptorSet_T;
static constexpr uint32_t osvgpu_max_push_descriptors = 32;
// Set 0 of a graphics pipeline: one uniform buffer per stage and the fragment
// stage's textures and samplers, as separate descriptors at their limits.
static constexpr uint32_t osvgpu_max_graphics_bindings =
    2 + OSVGPU_SPIRV_SAMPLED_TEXTURES + OSVGPU_SPIRV_SAMPLED_SAMPLERS;
// Samplers and sampled images in one pipeline layout on a device with the
// sampled path; per stage the limit is the packet's slot count. Both are the
// Vulkan 1.0 required minimums, as are the per-stage values.
static constexpr uint32_t osvgpu_max_set_sampled_descriptors = 96;
static_assert(OSVGPU_SPIRV_SAMPLED_TEXTURES >= 16 && OSVGPU_SPIRV_SAMPLED_SAMPLERS >= 16,
    "the sampled limits are the required minimums");
// The fragment texture and sampler slots of a pipeline's shader, each with the
// set 0 binding that supplies it (vulkan/spirv_sampled.inc). A texture is a
// uniform texel buffer when `buffer` is set.
struct osvgpu_pipeline_sampled {
    uint32_t texture_count, sampler_count;
    struct {
        uint32_t slot, binding;
        bool buffer;
    } textures[OSVGPU_SPIRV_SAMPLED_TEXTURES], samplers[OSVGPU_SPIRV_SAMPLED_SAMPLERS];
};
// The formats of uniform texel buffers on the sampled path: the 38 that Vulkan
// 1.0 requires, with the DXGI value the draw packet carries and the texel size.
static uint32_t sampled_texel_buffer_format(VkFormat format, uint32_t &element)
{
    // The packet carries DXGI numbers; A8B8G8R8_PACK32 has R8G8B8A8's bytes.
    static constexpr struct { VkFormat format; uint8_t packet, bytes; } formats[] = {
        {VK_FORMAT_R8_UNORM, 61, 1}, {VK_FORMAT_R8_SNORM, 63, 1},
        {VK_FORMAT_R8_UINT, 62, 1}, {VK_FORMAT_R8_SINT, 64, 1},
        {VK_FORMAT_R8G8_UNORM, 49, 2}, {VK_FORMAT_R8G8_SNORM, 51, 2},
        {VK_FORMAT_R8G8_UINT, 50, 2}, {VK_FORMAT_R8G8_SINT, 52, 2},
        {VK_FORMAT_R8G8B8A8_UNORM, 28, 4}, {VK_FORMAT_R8G8B8A8_SNORM, 31, 4},
        {VK_FORMAT_R8G8B8A8_UINT, 30, 4}, {VK_FORMAT_R8G8B8A8_SINT, 32, 4},
        {VK_FORMAT_B8G8R8A8_UNORM, 87, 4},
        {VK_FORMAT_A8B8G8R8_UNORM_PACK32, 28, 4},
        {VK_FORMAT_A8B8G8R8_SNORM_PACK32, 31, 4},
        {VK_FORMAT_A8B8G8R8_UINT_PACK32, 30, 4},
        {VK_FORMAT_A8B8G8R8_SINT_PACK32, 32, 4},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 24, 4},
        {VK_FORMAT_A2B10G10R10_UINT_PACK32, 25, 4},
        {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 26, 4},
        {VK_FORMAT_R16_UINT, 57, 2}, {VK_FORMAT_R16_SINT, 59, 2},
        {VK_FORMAT_R16_SFLOAT, 54, 2},
        {VK_FORMAT_R16G16_UINT, 36, 4}, {VK_FORMAT_R16G16_SINT, 38, 4},
        {VK_FORMAT_R16G16_SFLOAT, 34, 4},
        {VK_FORMAT_R16G16B16A16_UINT, 12, 8}, {VK_FORMAT_R16G16B16A16_SINT, 14, 8},
        {VK_FORMAT_R16G16B16A16_SFLOAT, 10, 8},
        {VK_FORMAT_R32_UINT, 42, 4}, {VK_FORMAT_R32_SINT, 43, 4},
        {VK_FORMAT_R32_SFLOAT, 41, 4},
        {VK_FORMAT_R32G32_UINT, 17, 8}, {VK_FORMAT_R32G32_SINT, 18, 8},
        {VK_FORMAT_R32G32_SFLOAT, 16, 8},
        {VK_FORMAT_R32G32B32A32_UINT, 3, 16}, {VK_FORMAT_R32G32B32A32_SINT, 4, 16},
        {VK_FORMAT_R32G32B32A32_SFLOAT, 2, 16}};
    for (const auto &entry : formats)
        if (entry.format == format) {
            element = entry.bytes;
            return entry.packet;
        }
    element = 0;
    return 0;
}
enum class osvgpu_recorded_command_type { copy, buffer_to_image, upload_d16, readback_d16, image_to_buffer, image_copy, image_blit, image_resolve, clear_image, clear_depth_image, update, fill, barrier, set_event, reset_event, wait_events, push_constants, push_descriptor_set, execute, bind_descriptor_sets, bind_descriptor_buffers, set_descriptor_buffer_offsets, bind_pipeline, dispatch, draw, reset_query_pool, begin_query, end_query, conditional_begin, conditional_end, copy_query_results, buffer_marker, write_timestamp };
struct osvgpu_pending_staging;
static constexpr uint32_t osvgpu_max_push_ranges = 6;

struct osvgpu_graphics_push_layout {
    // A valid layout uses each shader stage in at most one range.
    VkPushConstantRange ranges[osvgpu_max_push_ranges];
    uint32_t count;
};

#include "vulkan/event2_state.hpp"
struct osvgpu_deferred_read; // vulkan/draw_indirect.inc
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
struct osvgpu_draw_input {
    uint64_t image;
    uint32_t base_layer, layer_count;
    VkImageLayout layout;
};
#endif

struct VkRecordedCommand {
    VkRecordedCommand *next;
    osvgpu_recorded_command_type type;
    // Indirect draw, indirect dispatch or conditional rendering begin; owned by
    // this record.
    osvgpu_deferred_read *deferred;
    // Discarded while a conditional rendering predicate says so.
    bool conditional_applies;
    VkBuffer source, destination;
    uint64_t d16_buffer_generation, d16_image_id;
    uint32_t d16_layer;
    osvgpu_wddm_d16_upload d16_transfer;
    VkImageAspectFlags d24s8_read_aspect;
    VkShaderStageFlags push_stages;
    VkImage image;
    VkImage image2;
    uint64_t object_serials[4]; // vulkan/transfer_identity.inc
    uint64_t resolve_source_id, resolve_destination_id;
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    bool d16_resolve, d24s8_resolve;
#endif
    uint64_t draw_image_id, draw_framebuffer_id, draw_depth_id;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    osvgpu_draw_input draw_inputs[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS];
    uint32_t draw_input_mask;
    uint32_t draw_color_count;
    uint64_t draw_extra_colors[3];
    uint32_t draw_extra_base_layers[3];
#endif
    // An image_resolve record made by vkCmdEndRenderPass for a subpass resolve
    // attachment, and one whose destination is a transfer image (resolved into
    // a scratch attachment first).
    bool resolve_subpass, resolve_staged;
    bool draw_depth_layout, draw_depth_clear;
    VkImageLayout draw_depth_reference_layout;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    VkImageLayout draw_color_reference_layout;
#endif
    uint32_t draw_depth_value, draw_stencil_value, draw_depth_aspects;
    VkBuffer draw_indices;
    osvgpu_spirv_index_binding draw_index;
    uint32_t draw_clear[4];
    bool draw_layout_transition;
    VkImageLayout draw_old_layout, draw_new_layout;
    uint32_t draw_view_mask, draw_base_layer, draw_depth_base_layer;
    osvgpu_spirv_draw draw_state;
    uint32_t draw_instances, draw_first_instance, draw_ordinal;
    uint32_t draw_depth_compare; // Zero selects the color-only packet.
    bool draw_depth_write;
    bool draw_stencil_test, draw_stencil_front_ccw;
    osvgpu_spirv_stencil_face draw_stencil[2];
    osvgpu_spirv_depth_bias draw_depth_bias; // All zero: no offset.
    osvgpu_draw_fragment_state draw_fragment; // vulkan/fragment_restriction.inc
    osvgpu_spirv_raster_state draw_raster; // vulkan/raster_state.inc
    VkDeviceSize draw_vertex_bytes;
    uint32_t draw_vertex_stride; // An empty draw's packet does not carry it.
    bool draw_uses_raster;
    osvgpu_spirv_output_state draw_output; // vulkan/output_state.inc
    bool draw_uses_output;
    VkEvent event;
    VkEvent *wait_events;
    uint32_t wait_event_count;
    VkPipelineStageFlags event_stage;
    uint32_t region_count;
    VkBufferCopy *regions;
    VkBufferImageCopy *image_regions;
    VkImageCopy *image_copy_regions;
    VkImageBlit *image_blit_regions;
    VkFilter image_blit_filter;
    VkImageLayout image_layout;
    VkImageLayout image_layout2;
    VkDeviceSize offset, size;
    uint32_t push_offset, push_size;
    osvgpu_graphics_push_layout graphics_push_layout;
    void *payload;
    uint32_t fill_value;
    unsigned char clear_texel[16];
    VkPipelineStageFlags src_stage, dst_stage;
    VkPipelineStageFlags2 src_stage2, dst_stage2;
    // The legacy barrier arrays above cannot hold 64-bit access masks.
    VkAccessFlags2 src_access2, dst_access2;
    // vulkan/events2.inc. dependency2 is set in a vkCmdSetEvent2 record, and
    // wait_dependencies2, one per event, in a vkCmdWaitEvents2 record.
    osvgpu_dependency2 *dependency2;
    osvgpu_dependency2 **wait_dependencies2;
    bool barrier2_no_layout_transition;
    VkDependencyFlags dependency_flags;
    uint32_t memory_barrier_count, buffer_barrier_count;
    VkMemoryBarrier *memory_barriers;
    VkBufferMemoryBarrier *buffer_barriers;
    uint32_t image_barrier_count;
    VkImageMemoryBarrier *image_barriers;
    VkCommandBuffer *secondary_buffers;
    uint32_t secondary_count;
    // Link in the owning primary's published list. See command_pool_lock.
    VkRecordedCommand *next_execute;
    uint8_t *push_data;
    VkPipelineBindPoint bind_point;
    VkPipelineLayout pipeline_layout;
    uint32_t first_set, descriptor_set_count, dynamic_offset_count;
    VkDescriptorSet *descriptor_sets;
    uint64_t descriptor_layout_generation;
    uint64_t descriptor_set_generations[4];
    uint32_t *dynamic_offsets;
    VkDescriptorBufferBindingInfoEXT *descriptor_buffer_bindings;
    uint32_t descriptor_buffer_binding_count;
    uint32_t first_descriptor_buffer_set;
    uint32_t descriptor_buffer_set_count;
    uint32_t *descriptor_buffer_indices;
    VkDeviceSize *descriptor_buffer_offsets;
    uint32_t descriptor_set;
    uint32_t push_descriptor_write_count;
    VkShaderStageFlags push_descriptor_stage_flags;
    VkWriteDescriptorSet *push_descriptor_writes;
    uint8_t *push_descriptor_payloads;
    VkDescriptorSet_T *push_set; // inside push_descriptor_payloads
    size_t push_descriptor_payload_count;
    uint32_t push_descriptor_payload_bytes;
    VkPipeline pipeline;
    uint32_t dispatch_x, dispatch_y, dispatch_z, dispatch_base[3];
    VkQueryPool query_pool; // vulkan/events_queries.inc
    uint64_t query_pool_id;
    uint32_t query_first, query_count;
    // vulkan/query_copy_marker.inc: the destination buffer's generation, and the
    // layout of copied query results.
    uint64_t write_generation;
    VkDeviceSize query_stride;
    VkQueryResultFlags query_flags;
    const VkRecordedCommand *compute_descriptors;
};
static VkRecordedCommand *allocate_recorded_command(VkCommandBuffer,
    osvgpu_recorded_command_type);
// True if the record supplies set 0 of its bind point.
static bool record_supplies_set_zero(const VkRecordedCommand &record)
{
    return record.type == osvgpu_recorded_command_type::bind_descriptor_sets ||
        (record.type == osvgpu_recorded_command_type::push_descriptor_set &&
            !record.descriptor_set);
}
static bool command_buffer_recording(VkCommandBuffer);
struct VkQueue_T {
    VK_LOADER_DATA loader;
    VkDevice_T *owner;
    uint32_t family, index;
    VkDebugUtilsLabelRecord_T *debug_label_stack;
    uint32_t debug_label_depth;
    // The latest vkQueueInsertDebugUtilsLabelEXT, kept until the next queue
    // label operation.
    VkDebugUtilsLabelRecord_T *debug_label_inserted;
    uint64_t debug_label_suppressed_depth;
};
struct osvgpu_pending_staging {
    osvgpu_pending_staging *next;
    D3DKMT_HANDLE allocation;
    void *backing;
};
struct osvgpu_submission_staging {
    osvgpu_submission_staging *next;
    VkRecordedCommand *command;
    D3DKMT_HANDLE allocation;
    void *backing;
    UINT bytes;
    osvgpu_pending_staging *pending;
};
struct osvgpu_submission_layout {
    osvgpu_submission_layout *next;
    uint32_t layer;
    VkImage image;
    VkImageLayout layout;
    VkImageLayout additional_mip_layouts[OSVGPU_MAX_MIP_LEVELS - 1];
};
struct osvgpu_submission_semaphore {
    osvgpu_submission_semaphore *next;
    VkSemaphore semaphore;
    bool planned_signaled;
};
struct osvgpu_submission_command {
    osvgpu_submission_command *next;
    VkCommandBuffer buffer;
};
struct osvgpu_submission_dispatch {
    osvgpu_submission_dispatch *next;
    const VkRecordedCommand *command;
    VkBuffer storage;
    osvgpu_wddm_compute_prepare packet;
    VkImage images[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS];
    osvgpu_wddm_compute_general general{};
    VkBuffer buffers[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS]{};
};
struct osvgpu_submission_resource {
    osvgpu_submission_resource *next;
    void *object;
    bool image, event;
};
struct osvgpu_submission_timeline_values {
    osvgpu_submission_timeline_values *next;
    uint32_t batch_index;
    uint32_t wait_count, signal_count;
    uint64_t *wait_values, *signal_values;
};
// Event states in queue order while a submission is checked
// (vulkan/events_queries.inc).
struct osvgpu_submission_event {
    osvgpu_submission_event *next;
    VkEvent event;
    bool signaled, changes_state;
    osvgpu_event_signal signal;
    const osvgpu_dependency2 *dependency2;
};
struct osvgpu_submission_events {
    osvgpu_submission_event *head = nullptr;
    osvgpu_submission_events() = default;
    osvgpu_submission_events(const osvgpu_submission_events &) = delete;
    osvgpu_submission_events &operator=(const osvgpu_submission_events &) = delete;
    ~osvgpu_submission_events()
    {
        while (head) {
            auto *next = head->next;
            std::free(head);
            head = next;
        }
    }
};
// Copied submit inputs share the submission's lifetime, including rollback.
struct osvgpu_submit_inputs {
    VkSubmitInfo *batches = nullptr;
    uint32_t initialized = 0;
    osvgpu_submit_inputs() = default;
    osvgpu_submit_inputs(const osvgpu_submit_inputs &) = delete;
    osvgpu_submit_inputs &operator=(const osvgpu_submit_inputs &) = delete;
    ~osvgpu_submit_inputs();
    VkResult copy(VkDevice device, uint32_t count, const VkSubmitInfo *source);
};
struct osvgpu_submission_uniform_draw {
    osvgpu_submission_uniform_draw *next;
    const VkRecordedCommand *command;
    osvgpu_spirv_uniform_binding bindings[2];
    D3DKMT_HANDLE allocations[2];
    uint8_t push_values[2][128];
    // A uniform range the draw cannot bind in place, copied into a private
    // allocation when the draw executes. Zero bytes: none.
    struct {
        VkBuffer source;
        VkDeviceSize offset;
        uint32_t bytes;
        void *target;
    } copies[2];
    D3DKMT_HANDLE draw_ids;
    void *draw_id_backing;
    osvgpu_submission_textures textures;
};
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
static constexpr uint32_t osvgpu_color_attachment_layers = 6;
#else
static constexpr uint32_t osvgpu_color_attachment_layers = 1;
#endif

struct osvgpu_submission {
    osvgpu_submit_inputs inputs;
    osvgpu_submission_staging *head, *tail, *cursor;
    osvgpu_submission_layout *layouts;
    osvgpu_submission_semaphore *semaphores;
    osvgpu_submission_command *commands;
    osvgpu_submission_resource *resources;
    osvgpu_submission_uniform_draw *uniform_draws;
    osvgpu_submission_dispatch *dispatches;
    VkQueryPool active_query;
    uint64_t occlusion_samples[osvgpu_color_attachment_layers];
    uint32_t occlusion_count;
    VkFence fence;
    osvgpu_submission_events events;
    osvgpu_submission_timeline_values *timeline_values;
    osvgpu_submission *timeline_next;
    VkDevice timeline_queue_owner;
    uint32_t timeline_cursor;
};
struct osvgpu_transfer_owner {
    osvgpu_wddm_probe_state backend;
    VkBuffer_T *pending_buffers;
    SRWLOCK staging_lock;
    osvgpu_pending_staging *pending_staging;
    osvgpu_transfer_owner *next;
};
struct VkBuffer_T {
    uint32_t linear_array_layers, linear_array_pitch;
    uint64_t generation;
    VkDevice_T *owner;
    uint32_t slot;
    VkBuffer_T *next;
    VkBuffer_T *retry_next;
    uint32_t view_refs;
    VkDeviceMemory memory;
    VkDeviceSize memory_offset;
    VkDeviceAddress gpu_address;
    VkDeviceSize size;
#ifdef OSVGPU_WDDM_FIXTURE
    VkDeviceAddress device_address;
#endif
    VkBufferUsageFlags usage;
    VkExtent2D attachment_extent;
    VkSampleCountFlagBits attachment_samples;
    uint32_t depth_attachment_format;
    osvgpu_umd_resource_desc optimal_color_desc;
    D3DKMT_HANDLE allocation;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    D3DKMT_HANDLE shared_resource, shared_mutex, shared_sync;
    bool shared_resident;
#endif
    VkAllocationCallbacks allocator;
    uint32_t pending_uses;
    bool live, destroy_requested, destroying;
};
struct VkBufferView_T {
    VkDevice_T *owner;
    VkBufferView_T *next;
    VkBuffer buffer;
    VkFormat format;
    VkDeviceSize offset, range;
    uint64_t serial; // distinguishes a view from a later one at its address
    VkAllocationCallbacks allocator;
    bool live;
};
struct VkDeviceMemory_T {
    VkDevice_T *owner;
    VkDeviceMemory_T *next;
    void *backing;
    VkDeviceSize size;
    VkDeviceSize committed_size;
    uint64_t dedicated_buffer_generation;
    uint64_t dedicated_image_serial;
    VkDeviceSize mapped_offset, mapped_size;
    uint32_t buffer_refs;
    uint32_t image_refs;
    VkAllocationCallbacks allocator;
    bool mapped, freed, owns_backing;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    HANDLE shared_texture;
    bool shared_exportable, shared_inherit;
#endif
    float priority; // vulkan/memory_priority.inc, guarded by sync_lock
};
// The trial build can allocate independent WDDM render targets for array
// layers. Keep the production image profile single-layer until the graphics
// recorder and submission path can select these allocations.

struct VkImage_T {
    VkDevice_T *owner;
    VkImage_T *next;
    VkImage_T *retry_next;
    uint64_t graphics_id;
    osvgpu_pending_staging *tiled_color;
    osvgpu_mip_layout optimal_color_layout;
    uint64_t serial; // vulkan/transfer_identity.inc
#ifdef OSVGPU_GDI_PRESENT
    enum class swapchain_state { available, acquired, presenting };
    bool swapchain_owned;
    swapchain_state present_state;
#endif
    struct VkImageView_T *views;
    VkBuffer storage;
    // Layered attachments: the storage of layers 1 and up.
    VkBuffer *additional_attachment_layers;
    VkDeviceMemory memory;
    VkAllocationCallbacks allocator;
    VkImageType type;
    VkFormat format;
    VkImageCreateFlags flags;
    VkImageLayout create_initial_layout;
    VkExtent3D extent;
    VkImageTiling tiling;
    VkSampleCountFlagBits samples;
    VkImageUsageFlags usage;
    VkImageLayout layout;
    VkDeviceSize row_pitch, plane_pitch, size;
    VkDeviceSize layer_stride;
    uint32_t mip_levels, array_layers;
    VkImageLayout additional_mip_layouts[OSVGPU_MAX_MIP_LEVELS - 1];
    VkImageLayout additional_layouts[OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS - 1];
    uint32_t pending_uses;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    bool win32_shared;
#endif
    bool live, destroy_requested, destroying;
};
// A layered attachment (it has a graphics id) has one allocation and one layout
// per layer. Every other image keeps its layers in one allocation under one
// layout, so any layer of it names those.
static uint32_t image_state_layer(VkImage image, uint32_t layer)
{
    return image->graphics_id ? layer : 0;
}

static VkBuffer image_layer_storage(VkImage image, uint32_t layer)
{
    if (!image->graphics_id) return layer < image->array_layers ? image->storage : nullptr;
    if (!layer) return image->storage;
    if (!image->additional_attachment_layers || layer >= image->array_layers) return nullptr;
    return image->additional_attachment_layers[layer - 1];
}

static VkImageLayout &image_layer_layout(VkImage image, uint32_t layer)
{
    layer = image_state_layer(image, layer);
    return layer ? image->additional_layouts[layer - 1] : image->layout;
}


struct VkImageView_T {
    VkDevice_T *owner;
    VkImage image;
    uint64_t serial; // descriptors keep it to detect a destroyed or reused view
    VkImageView_T *next;
    VkAllocationCallbacks allocator;
    VkImageViewType type;
    VkFormat format;
    VkImageUsageFlags usage;
    VkImageSubresourceRange range;
    bool live;
};
struct VkFence_T {
    VkDevice_T *owner;
    VkFence_T *next;
    VkAllocationCallbacks allocator;
    bool signaled;
    bool in_flight;
};
struct VkSemaphore_T {
    VkDevice_T *owner;
    VkSemaphore_T *next;
    VkAllocationCallbacks allocator;
    bool timeline;
    bool signaled;
    uint64_t value;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    D3DKMT_HANDLE monitored_fence;
    const volatile uint64_t *monitored_value;
    HANDLE external_handle;
    bool external_exportable, external_inherit;
#endif
    osvgpu_submission *reservation;
};
struct VkShaderModule_T {
    VkDevice_T *owner;
    VkShaderModule_T *next;
    bool allocator_explicit;
    VkAllocationCallbacks allocator;
    uint32_t *code;
    size_t code_size;
    bool declares_draw_parameters;
};
struct VkPipeline_T {
    VkDevice_T *owner;
    VkPipeline_T *next;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
    uint32_t recording_refs;
    bool destroy_requested;
    HMODULE compiler_module;
    osvgpu_compiler_free_fn compiler_free;
    struct osvgpu_compiled_program program;
    bool graphics, per_instance, compute_grid, compute_tiled, compute_dispatch_base;
    uint32_t draw_ids, compute_storage_offset;
    osvgpu_spirv_compute_profile *general_compute;
    uint32_t compute_local[3], compute_shared_bytes, compute_barriers, compute_access;
    uint32_t compute_image_count;
    struct { uint32_t binding, access; } compute_images[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS];
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    bool dynamic_rendering;
    VkSampleCountFlagBits rendering_samples;
#endif
    bool depth_attachment, depth_test, depth_write;
    bool msaa4; // made for the 4x colour profile
    uint32_t subpass, subpass_count; // Of the graphics pipeline's render pass.
    VkCompareOp depth_compare;
    VkFormat depth_format;
    bool stencil_test;
    VkStencilOpState stencil[2];
    bool dynamic_viewport, dynamic_scissor;
    osvgpu_pipeline_fragment_state fragment; // graphics pipelines only
    osvgpu_pipeline_raster raster; // vulkan/raster_state.inc
    osvgpu_wddm_spirv_draw draw_packet;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    bool input_attachment;
    uint32_t input_binding_count, input_mask;
    VkDescriptorSetLayoutBinding input_bindings[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS];
    uint32_t input_descriptor_bindings[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS];
#endif
    osvgpu_pending_staging *graphics_storage[2 * osvgpu_color_attachment_layers];
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    osvgpu_wddm_spirv_draw view_packets[osvgpu_color_attachment_layers];
    uint32_t pipeline_view_mask;
#endif
    VkDescriptorSetLayoutBinding uniform_layout[osvgpu_max_graphics_bindings];
    // Owned copies of the immutable samplers uniform_layout points to.
    VkSampler layout_immutables[osvgpu_max_graphics_bindings];
    uint32_t uniform_layout_count;
    osvgpu_pipeline_sampled sampled;
    bool push_descriptor_layout; // set 0 takes pushed descriptors
    osvgpu_spirv_cbuf uniforms[2];
    uint32_t uniform_slots[2];
    osvgpu_graphics_push_layout graphics_push_layout;
    osvgpu_pipeline_introspection introspection; // vulkan/pipeline_introspection.hpp
};
struct VkSampler_T {
    VkDevice_T *owner;
    VkSampler_T *next;
    VkAllocationCallbacks allocator;
    bool allocator_explicit;
    VkSamplerCreateInfo create_info;
};
struct VkEvent_T {
    VkDevice_T *owner;
    VkEvent_T *next;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
    uint32_t pending_uses;
    bool destroy_requested;
    bool signaled;
    osvgpu_event_signal signal;
    osvgpu_dependency2 *dependency2; // of a signaled event only
};
// Every change of a signaled state goes through here. The caller holds
// sync_lock. A set of a signaled event has no effect, so its first signal
// stays. Returns the dependency the event gives up, to be released unlocked.
static osvgpu_dependency2 *change_event_signal(VkEvent_T *event, bool signaled,
    osvgpu_event_signal signal, osvgpu_dependency2 *dependency)
{
    if (signaled && event->signaled) return nullptr;
    osvgpu_dependency2 *retired = event->dependency2;
    event->dependency2 = signaled ? retain_dependency2(dependency) : nullptr;
    event->signal = signal;
    event->signaled = signaled;
    return retired;
}
struct VkPipelineCache_T {
    VkDevice_T *owner;
    VkPipelineCache_T *next;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
    uint8_t *data;
    size_t data_size;
};
struct VkDescriptorSetLayout_T {
    VkDevice_T *owner;
    VkDescriptorSetLayout_T *next;
    VkDescriptorSetLayoutCreateFlags flags;
    uint32_t binding_count;
    VkDescriptorSetLayoutBinding *bindings;
#ifdef OSVGPU_WDDM_FIXTURE
    VkDeviceSize *descriptor_buffer_binding_offsets;
    VkDeviceSize descriptor_buffer_size;
#endif
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
};
struct VkDescriptorUpdateTemplate_T {
    VkDevice_T *owner;
    VkDescriptorUpdateTemplate_T *next;
    VkDescriptorUpdateTemplateEntry *entries;
    uint32_t entry_count;
    VkDescriptorUpdateTemplateType template_type;
    VkPipelineBindPoint pipeline_bind_point;
    VkPipelineLayout pipeline_layout;
    uint32_t set;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
};
struct osvgpu_pipeline_set_layout {
    VkDescriptorSetLayoutCreateFlags flags;
    uint32_t binding_count;
    VkDescriptorSetLayoutBinding *bindings;
#ifdef OSVGPU_WDDM_FIXTURE
    VkDeviceSize descriptor_buffer_size;
    VkDeviceSize *descriptor_buffer_binding_offsets;
#endif
};
struct VkPipelineLayout_T {
    uint64_t generation;
    VkDevice_T *owner;
    VkPipelineLayout_T *next;
    VkPipelineLayoutCreateFlags flags;
    uint32_t set_layout_count;
    osvgpu_pipeline_set_layout *set_layouts;
    uint32_t push_constant_range_count;
    VkPushConstantRange *push_constant_ranges;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
};
static constexpr size_t osvgpu_descriptor_type_count =
    static_cast<size_t>(VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) + 1;
struct VkDescriptorPool_T {
    VkDevice_T *owner;
    VkDescriptorPool_T *next;
    VkDescriptorSet sets;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
    VkDescriptorPoolCreateFlags flags;
    uint32_t max_sets;
    uint32_t allocated_sets;
    uint64_t capacity[osvgpu_descriptor_type_count];
    uint64_t used[osvgpu_descriptor_type_count];
};
struct osvgpu_descriptor_payload {
    union {
        VkDescriptorImageInfo image;
        VkDescriptorBufferInfo buffer;
        VkBufferView texel_buffer_view;
    };
    uint64_t buffer_generation;
};
struct VkDescriptorSet_T {
    uint64_t generation;
    VkDevice_T *owner;
    VkDescriptorPool pool;
    VkDescriptorSet next;
    VkDescriptorSetLayoutCreateFlags layout_flags;
    uint32_t binding_count;
    VkDescriptorSetLayoutBinding *bindings;
    uint64_t descriptor_counts[osvgpu_descriptor_type_count];
    osvgpu_descriptor_payload *payloads;
    size_t payload_count;
};
struct osvgpu_descriptor_set_layout_snapshot {
    VkDescriptorSetLayoutCreateFlags flags;
    uint32_t binding_count;
    VkDescriptorSetLayoutBinding *bindings;
    uint64_t descriptor_counts[osvgpu_descriptor_type_count];
};

static void release_descriptor_layout_snapshots(
    osvgpu_descriptor_set_layout_snapshot *snapshots, uint32_t count)
{
    if (!snapshots) return;
    for (uint32_t i = 0; i < count; ++i) std::free(snapshots[i].bindings);
    std::free(snapshots);
}
#include "vulkan/draw_state.hpp"
#include "vulkan/recording_profile.inc"
struct VkCommandPool_T {
    VkDevice_T *owner;
    VkCommandPool_T *next;
    VkCommandBuffer_T *buffers;
    VkAllocationCallbacks allocator;
    bool live;
    VkCommandPoolCreateFlags flags;
};
enum class osvgpu_command_state { initial, recording, executable, invalid };
struct VkCommandBuffer_T {
    VK_LOADER_DATA loader;
    VkDevice_T *owner;
    osvgpu_dynamic_state *dynamic_state; // vulkan/dynamic_state.inc
    VkCommandPool pool;
    VkCommandBuffer_T *next;
    bool live, bad_command;
    // Set while vkCmdSetEvent2 asks for the barrier checks alone.
    bool barrier_check_only;
    uint8_t conditional; // osvgpu_conditional_*, vulkan/draw_indirect.inc
    VkResult recording_error;
    // Atomic because resetting or freeing a secondary invalidates the primaries
    // that refer to it, possibly while another thread owns that primary.
    std::atomic<osvgpu_command_state> state;
    VkCommandBufferLevel level;
    VkCommandBufferUsageFlags usage;
    bool submitted_once;
    uint8_t push_constant_stage_state[6][128];
    bool push_constant_stage_valid[6][128];
    uint32_t pending_occurrences;
    VkRecordedCommand *commands;
    // The execute records of "commands", published for the cross-pool scan.
    // Guarded by VkDevice_T::command_pool_lock.
    VkRecordedCommand *executes;
    // The WDDM graphics path (vulkan/spirv_graphics.inc).
    uint64_t graphics_target, graphics_framebuffer, graphics_depth;
    uint32_t graphics_view_mask, graphics_base_layer, graphics_depth_base_layer;
    VkImageLayout graphics_depth_final_layout, graphics_depth_reference_layout;
    // The 4x colour profile of the active render pass, and its resolve
    // attachment, if any.
    bool graphics_msaa4;
    VkImage graphics_msaa_source, graphics_msaa_destination;
    uint64_t graphics_msaa_source_id, graphics_msaa_destination_id;
    VkImageLayout graphics_msaa_initial, graphics_msaa_final;
    VkFormat graphics_depth_format;
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    VkImage graphics_resolve_source, graphics_resolve_destination;
    uint64_t graphics_resolve_source_id, graphics_resolve_destination_id;
    VkImageLayout graphics_resolve_initial, graphics_resolve_final;
    bool graphics_resolve_d24s8;
#endif
    uint32_t graphics_clear[4];
    VkBuffer graphics_vertices, graphics_indices;
    osvgpu_vertex_binding graphics_binding; // Of graphics_vertices.
    VkDeviceSize graphics_index_offset;
    uint32_t graphics_index_element_bytes;
    bool graphics_drew;
    VkRect2D graphics_render_area;
    VkImageLayout graphics_final_layout;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    VkImageLayout graphics_color_reference_layout;
    VkSampleCountFlagBits graphics_rendering_samples;
#endif
    osvgpu_graphics_pass graphics_pass; // vulkan/subpasses.hpp
    VkSubpassContents graphics_contents; // Of the current subpass of a primary.
    osvgpu_graphics_inheritance graphics_inherit; // vulkan/subpasses.hpp
    // The active occlusion query (vulkan/events_queries.inc).
    VkQueryPool query_pool;
    uint32_t query_index;
    uint64_t query_render_target;
    bool query_saw_work;
    // vulkan/draw_state.hpp. Owned by the recording thread; the cross-pool
    // scan never reads it.
    osvgpu_draw_state *draw_state;
    VkDebugUtilsLabelRecord_T *debug_label_stack;
    uint64_t debug_label_suppressed_depth;
    VkDebugUtilsLabelRecord_T *debug_label_head;
    VkDebugUtilsLabelRecord_T *debug_label_tail;
    osvgpu_marker_command *marker_head, *marker_tail; // vulkan/debug_marker.inc
};
enum class osvgpu_debug_label_action : uint32_t { begin, end, insert };
struct VkDebugUtilsLabelRecord_T {
    VkDebugUtilsLabelRecord_T *next;
    VkDebugUtilsLabelRecord_T *parent;
    osvgpu_debug_label_action action;
    char *name;
    float color[4];
};
struct VkDebugUtilsObjectTag_T {
    VkDebugUtilsObjectTag_T *next;
    uint64_t tag_name;
    size_t size;
    void *bytes;
};
struct VkDebugUtilsObjectMetadata_T {
    VkDebugUtilsObjectMetadata_T *next;
    VkObjectType type;
    uint64_t handle;
    char *name;
    VkDebugUtilsObjectTag_T *tags;
};
struct VkDevice_T {
    VK_LOADER_DATA loader;
    VkPhysicalDevice physical;
    VkAllocationCallbacks allocator;
    osvgpu_transfer_owner *transfer;
    VkQueue_T queue;
    VkBuffer_T buffers[2];
    VkDeviceMemory_T fixture_memories[2];
    VkBuffer_T *owned_buffers;
#ifdef OSVGPU_WDDM_FIXTURE
    VkDeviceAddress next_fixture_buffer_address;
#endif
    VkBufferView_T *buffer_views;
    VkDeviceMemory_T *memories;
    VkImage_T *images;
    uint64_t next_graphics_image_id, next_graphics_framebuffer_id;
#ifdef OSVGPU_GDI_PRESENT
    struct osvgpu_gdi_swapchain *swapchains;
    bool swapchain_enabled;
#endif
    uint32_t memory_allocation_count;
    VkDeviceSize allocated_memory_bytes;
    uint32_t memory_operations_in_flight;
    bool memory_tearing_down;
    VkCommandPool command_pools;
    VkFence_T *fences;
    VkSemaphore_T *semaphores;
    VkEvent_T *events;
    VkQueryPool query_pools; // guarded by sync_lock
    uint64_t next_query_pool_id;
    VkPipelineCache_T *pipeline_caches;
    VkShaderModule_T *shader_modules;
    VkPipeline pipelines;
    VkSampler_T *samplers;
    uint32_t sampler_count;
    VkDescriptorSetLayout_T *descriptor_set_layouts;
    VkDescriptorUpdateTemplate_T *descriptor_update_templates;
    VkPipelineLayout_T *pipeline_layouts;
    VkDescriptorPool_T *descriptor_pools;
    VkRenderPass render_passes;
    VkFramebuffer framebuffers;
    uint64_t descriptor_generation;
    VkDebugUtilsObjectMetadata_T *debug_utils_metadata;
    // vulkan/debug_marker.inc. marker_lock guards the list of named objects.
    bool debug_marker_enabled;
    SRWLOCK marker_lock;
    osvgpu_marker_object *marker_objects;
    // vulkan/validation_cache.inc. The list is guarded by validation_lock, each
    // cache's entries by its own lock.
    VkValidationCacheEXT_T *validation_caches;
    SRWLOCK validation_lock;
    bool validation_cache_enabled;
    bool maintenance1_enabled;
    bool dedicated_allocation_enabled;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    bool dynamic_rendering_extension, dynamic_rendering_feature;
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    bool depth_stencil_resolve_enabled;
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    bool maintenance2_enabled;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
    bool renderpass2_enabled;
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    bool multiview_enabled;
#endif
    bool maintenance3_enabled;
    uint32_t dynamic_state_groups; // vulkan/dynamic_state.inc
    uint32_t fragment_restriction; // OSVGPU_RESTRICT_* enabled on this device
    uint32_t output_features; // vulkan/output_state.inc
    bool index_type_uint8_enabled;
    bool bind_memory2_enabled;
    bool device_group_enabled;
    bool memory_requirements2_enabled;
    bool map_memory2_enabled;
    bool copy_commands2_enabled; // vulkan/transfer2.inc
    bool host_image_copy_enabled, host_image_copy_feature; // vulkan/host_image_copy.inc
    bool timeline_semaphore_extension_enabled;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    bool external_semaphore_win32_enabled, external_memory_win32_enabled;
    uint32_t host_memory_type;
#endif
    bool timeline_semaphore_enabled;
    bool device_memory_requirements_fixture_enabled;
    bool descriptor_update_template_enabled;
    bool push_descriptor_enabled; // VK_KHR_push_descriptor
    bool host_query_reset_enabled; // VK_EXT_host_query_reset
    // VK_KHR_synchronization2 (vulkan/synchronization2.inc). The feature also
    // allows an empty legacy stage mask and the two generic image layouts.
    bool synchronization2_enabled, synchronization2_feature;
    bool pipeline_feedback_enabled; // VK_EXT_pipeline_creation_feedback
#ifdef OSVGPU_RECORDING_FIXTURE
    uint32_t api_version, profile_extensions;
    osvgpu_profile_features features; // vulkan/recording_profile.inc
#endif
    uint32_t draw_extensions; // osvgpu_draw_ext_*, vulkan/draw_extensions.inc
    uint32_t draw_features;   // osvgpu_draw_feature_* the application enabled
    osvgpu_introspection_device introspection; // vulkan/pipeline_introspection.inc
    SRWLOCK sync_lock;
    CONDITION_VARIABLE sync_changed;
    // Command registry lock. Creating and destroying command pools does not
    // externally synchronize the device, and resetting or freeing a secondary
    // has to find the primaries of other pools that refer to it. Applications
    // only synchronize each pool, so those primaries may be in use elsewhere.
    //
    // It guards:
    //   command_pools and VkCommandPool_T::next;
    //   VkCommandPool_T::buffers and VkCommandBuffer_T::next;
    //   VkCommandBuffer_T::executes and VkRecordedCommand::next_execute.
    //
    // Writers hold it exclusively. A thread that reads another pool's data holds
    // it at least shared. A pool's buffer list and a buffer's executes list are
    // written only by the thread that externally synchronizes that pool, so that
    // thread may read them without the lock, as may whoever has unlinked the
    // whole pool.
    //
    // The cross-pool scan reads only the data above and fields fixed before a
    // buffer is linked (level), and writes only the atomic state. It never
    // follows VkCommandBuffer_T::commands. A published execute record and its
    // secondary array do not change, and the owner withdraws it before freeing
    // it.
    //
    // Lock order: sync_lock, then command_pool_lock. Nothing is acquired and no
    // application callback runs while command_pool_lock is held.
    SRWLOCK command_pool_lock;
    bool queue_busy;
    // vulkan/queue_worker.inc: the thread of the last submission that did not
    // execute on its caller, and whether that submission is still in flight.
    HANDLE queue_worker;
    bool queue_deferred; // guarded by sync_lock
    bool lost;
    // vulkan/host_objects.inc. private_data_lock is a leaf lock.
    SRWLOCK private_data_lock;
    VkPrivateDataSlot_T *private_data_slots;
    // Slot storage reserved at device creation, and the unused part of it.
    VkPrivateDataSlot_T *private_data_reservation, *private_data_unused;
    VkDeferredOperationKHR_T *deferred_operations; // guarded by sync_lock
    bool private_data_enabled;
    bool deferred_host_operations_enabled;
    // vulkan/memory_priority.inc and vulkan/query_copy_marker.inc.
    bool memory_priority_feature, pageable_memory_extension_enabled;
    bool buffer_marker_enabled;
    // vulkan/calibrated_timestamps.inc
    bool calibrated_ext_enabled, calibrated_khr_enabled;
    SRWLOCK calibration_lock;
    struct osvgpu_pending_staging *calibration_report;
#ifdef OSVGPU_WDDM_FIXTURE
    HANDLE event_wait_entered;
#endif
    osvgpu_submission *timeline_head, *timeline_tail;
    bool timeline_progressing;
    bool timeline_progress_requested;
#ifndef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    HANDLE timeline_worker;
    bool timeline_worker_stop;
#endif
};
// What a recorder may use. Only the recording fixture enables these features;
// elsewhere the commands that need the first three are not resolved. The plain
// WDDM fixture reaches the push recorders through private exports.
#ifdef OSVGPU_RECORDING_FIXTURE
static bool device_has_dynamic_rendering(const VkDevice_T *device)
{
    return device->features.dynamic_rendering;
}
static bool device_has_maintenance6(const VkDevice_T *device)
{
    return device->features.maintenance6;
}
// VUID-vkCmdBindVertexBuffers2-None-08971
static bool device_allows_vertex_buffers2(const VkDevice_T *device)
{
    return device->features.extended_dynamic_state ||
        device->physical->instance->api_version >= VK_API_VERSION_1_3;
}
static bool device_allows_push_descriptors(const VkDevice_T *device)
{
    return (device->profile_extensions & OSVGPU_EXT_PUSH_DESCRIPTOR) ||
        device->features.push_descriptor;
}
// VK_ATTACHMENT_LOAD_OP_NONE: core 1.4. The two load_store_op_none extensions,
// which also add it, are not offered.
static bool device_has_load_op_none(const VkDevice_T *device)
{
    return device->api_version >= VK_API_VERSION_1_4;
}
// VK_ATTACHMENT_STORE_OP_NONE: core 1.3 or VK_KHR_dynamic_rendering.
static bool device_has_store_op_none(const VkDevice_T *device)
{
    return device->api_version >= VK_API_VERSION_1_3 ||
        (device->profile_extensions & OSVGPU_EXT_DYNAMIC_RENDERING);
}
static bool device_has_core12_structures(const VkDevice_T *device)
{
    return device && device->api_version >= VK_API_VERSION_1_2;
}
#else
static bool device_has_dynamic_rendering([[maybe_unused]] const VkDevice_T *device)
{
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    return device && device->dynamic_rendering_feature;
#else
    return false;
#endif
}
static bool device_has_maintenance6(const VkDevice_T *) { return false; }
static bool device_allows_vertex_buffers2(const VkDevice_T *) { return false; }
#ifdef OSVGPU_WDDM_FIXTURE
static bool device_allows_push_descriptors(const VkDevice_T *) { return true; }
#else
static bool device_allows_push_descriptors(const VkDevice_T *device)
{
    return device && device->push_descriptor_enabled;
}
#endif
static bool device_has_load_op_none(const VkDevice_T *) { return false; }
static bool device_has_store_op_none([[maybe_unused]] const VkDevice_T *device)
{
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    return device && device->dynamic_rendering_extension;
#else
    return false;
#endif
}
static bool device_has_core12_structures(const VkDevice_T *) { return false; }
#endif
static void debug_utils_clear_object_metadata(VkDevice device, VkObjectType type,
    uint64_t key);
static void private_data_forget(VkDevice device, VkObjectType type, uint64_t handle);
static void release_device_host_objects(VkDevice device);
static void fill_host_object_features(void *chain);
static PFN_vkVoidFunction host_object_proc_addr(VkDevice device, const char *name,
    const VkInstance_T *instance = nullptr);
static void fill_memory_priority_features(void *chain);
static PFN_vkVoidFunction memory_priority_proc_addr(VkDevice device, const char *name);
static PFN_vkVoidFunction host_write_proc_addr(VkDevice device, const char *name);
template <typename T> static uint64_t debug_utils_handle_key(T handle);
static void clear_command_buffer_debug_labels(VkCommandBuffer buffer);
static void debug_marker_forget_object(VkDevice device, VkObjectType type, uint64_t key);
static void debug_marker_clear_commands(VkCommandBuffer buffer);
static void release_pipeline(VkPipeline pipeline);
static bool owns_query_pool(VkDevice device, uint64_t key); // sync_lock held
static PFN_vkVoidFunction event_query_proc_addr(const char *name);
// vulkan/draw_recording.inc. Every command that appends a record or changes
// command buffer state asks this first. False: the buffer is now rejected and
// the caller must return without doing either.
static bool admit_command(VkCommandBuffer buffer, osvgpu_command_class command_class);
static VKAPI_ATTR void VKAPI_CALL cmd_bind_pipeline(VkCommandBuffer,
    VkPipelineBindPoint, VkPipeline);
static VKAPI_ATTR void VKAPI_CALL cmd_dispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc_addr(VkDevice, const char *);
#ifdef OSVGPU_WDDM_FIXTURE
static bool fixture_compute_recording(VkDevice, VkPipeline);
#endif
static void reset_recording(VkCommandBuffer_T &);
#ifdef _WIN32
static VkPipelineLayout find_pipeline_layout(VkDevice, VkPipelineLayout);
static VkPipelineCache find_pipeline_cache(VkDevice, VkPipelineCache);
static VkAllocationCallbacks effective_pipeline_cache_allocator(VkDevice,
    const VkAllocationCallbacks *);
static VKAPI_ATTR VkResult VKAPI_CALL create_shader_module(VkDevice,
    const VkShaderModuleCreateInfo *, const VkAllocationCallbacks *, VkShaderModule *);
static VKAPI_ATTR void VKAPI_CALL destroy_shader_module(VkDevice, VkShaderModule,
    const VkAllocationCallbacks *);
#endif

#ifdef OSVGPU_WDDM_FIXTURE
extern bool fixture_wddm_candidate(LUID);
extern bool fixture_wddm_pin_module();
extern const osvgpu_wddm_calls fixture_wddm_calls;
#endif
static SRWLOCK pending_transfer_lock = SRWLOCK_INIT;
static osvgpu_transfer_owner *pending_transfers;
static bool retain_transfer_module()
{
#ifdef OSVGPU_WDDM_FIXTURE
    return fixture_wddm_pin_module();
#else
    HMODULE module{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&pending_transfer_lock), &module) != 0;
#endif
}
static const osvgpu_wddm_calls &transfer_calls()
{
#ifdef OSVGPU_WDDM_FIXTURE
    return fixture_wddm_calls;
#else
    static const osvgpu_wddm_calls calls{
        D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo, D3DKMTCreateDevice,
        D3DKMTCreateContext, osvgpu_kmt_create_allocation, osvgpu_kmt_destroy_allocation,
        D3DKMTDestroyContext, osvgpu_kmt_destroy_device, D3DKMTCloseAdapter,
        D3DKMTRender, D3DKMTSignalSynchronizationObjectFromGpu2, D3DKMTLock, D3DKMTUnlock, D3DKMTEscape
    };
    return calls;
#endif
}

#include "vulkan/win32_texture_kmt.inc"

template <typename T>
static T *allocate_vulkan_object(const VkAllocationCallbacks *allocator,
    VkSystemAllocationScope scope)
{
    void *storage = allocator
        ? allocator->pfnAllocation(allocator->pUserData, sizeof(T), alignof(T), scope)
        : std::malloc(sizeof(T));
    return storage ? new (storage) T{} : nullptr;
}

template <typename T>
static void free_vulkan_object(T *object, const VkAllocationCallbacks &allocator)
{
    if (!object) return;
    const auto free_callback = allocator.pfnFree;
    void *const user_data = allocator.pUserData;
    object->~T();
    if (free_callback) free_callback(user_data, object);
    else std::free(object);
}

#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_command_record_allocations_before_failure = -1;
#endif

static void *allocate_command_storage(VkCommandPool pool, size_t bytes, size_t alignment,
    VkSystemAllocationScope scope = VK_SYSTEM_ALLOCATION_SCOPE_OBJECT)
{
#ifdef OSVGPU_WDDM_FIXTURE
    if (fixture_command_record_allocations_before_failure == 0) return nullptr;
    if (fixture_command_record_allocations_before_failure > 0)
        --fixture_command_record_allocations_before_failure;
#endif
    // Retained with the command buffer after the recording call returns.
    if (pool->allocator.pfnAllocation)
        return pool->allocator.pfnAllocation(pool->allocator.pUserData, bytes,
            alignment, scope);
    return std::malloc(bytes);
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" void osvgpu_vulkan_fixture_fail_command_record_allocation_after(int count)
{
    fixture_command_record_allocations_before_failure = count;
}
#endif

static void free_command_storage(VkCommandPool pool, void *storage)
{
    if (!storage) return;
    if (pool->allocator.pfnFree)
        pool->allocator.pfnFree(pool->allocator.pUserData, storage);
    else
        std::free(storage);
}

static void release_draw_state(VkCommandBuffer);

static void release_recorded_dependencies2(VkCommandPool pool,
    const VkRecordedCommand &command)
{
    release_dependency2(command.dependency2);
    if (!command.wait_dependencies2) return;
    for (uint32_t i = 0; i < command.wait_event_count; ++i)
        release_dependency2(command.wait_dependencies2[i]);
    free_command_storage(pool, command.wait_dependencies2);
}

static void free_recorded_commands(VkCommandBuffer buffer)
{
    clear_command_buffer_debug_labels(buffer);
    debug_marker_clear_commands(buffer);
    free_command_storage(buffer->pool, buffer->dynamic_state);
    buffer->dynamic_state = nullptr;
    // Withdraw the published execute records before any record is freed.
    if (buffer->executes) {
        AcquireSRWLockExclusive(&buffer->owner->command_pool_lock);
        buffer->executes = nullptr;
        ReleaseSRWLockExclusive(&buffer->owner->command_pool_lock);
    }
    // Runs application free callbacks, so outside command_pool_lock.
    release_draw_state(buffer);
    VkRecordedCommand *command = buffer->commands;
    while (command) {
        VkRecordedCommand *next = command->next;
        if (command->type == osvgpu_recorded_command_type::bind_pipeline && command->pipeline) {
            VkPipeline pipeline = command->pipeline;
            VkDevice device = pipeline->owner;
            bool retire = false;
            AcquireSRWLockExclusive(&device->sync_lock);
            if (pipeline->recording_refs) --pipeline->recording_refs;
            if (pipeline->destroy_requested && !pipeline->recording_refs) {
                auto **link = &device->pipelines;
                while (*link && *link != pipeline) link = &(*link)->next;
                if (*link == pipeline) { *link = pipeline->next; retire = true; }
            }
            ReleaseSRWLockExclusive(&device->sync_lock);
            if (retire) {
                debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_PIPELINE,
                    debug_utils_handle_key(pipeline));
                release_pipeline(pipeline);
            }
        }
        free_command_storage(buffer->pool, command->regions);
        free_command_storage(buffer->pool, command->image_regions);
        free_command_storage(buffer->pool, command->image_copy_regions);
        free_command_storage(buffer->pool, command->image_blit_regions);
        free_command_storage(buffer->pool, command->payload);
        free_command_storage(buffer->pool, command->push_data);
        free_command_storage(buffer->pool, command->memory_barriers);
        free_command_storage(buffer->pool, command->buffer_barriers);
        free_command_storage(buffer->pool, command->image_barriers);
        release_recorded_dependencies2(buffer->pool, *command);
        free_command_storage(buffer->pool, command->wait_events);
        free_command_storage(buffer->pool, command->secondary_buffers);
        free_command_storage(buffer->pool, command->descriptor_sets);
        free_command_storage(buffer->pool, command->dynamic_offsets);
        free_command_storage(buffer->pool, command->descriptor_buffer_bindings);
        free_command_storage(buffer->pool, command->descriptor_buffer_indices);
        free_command_storage(buffer->pool, command->descriptor_buffer_offsets);
        free_command_storage(buffer->pool, command->push_descriptor_writes);
        free_command_storage(buffer->pool, command->push_descriptor_payloads);
        free_command_storage(buffer->pool, command->deferred);
        command->~VkRecordedCommand();
        free_command_storage(buffer->pool, command);
        command = next;
    }
    buffer->commands = nullptr;
    buffer->graphics_target = 0;
    buffer->graphics_view_mask = buffer->graphics_base_layer = buffer->graphics_depth_base_layer = 0;
    buffer->graphics_depth = 0;
    buffer->graphics_msaa4 = false;
    buffer->graphics_msaa_source = buffer->graphics_msaa_destination = nullptr;
    buffer->graphics_vertices = nullptr;
    buffer->graphics_binding = {};
    buffer->graphics_indices = nullptr;
    buffer->graphics_drew = false;
    buffer->graphics_pass = {};
    buffer->graphics_contents = VK_SUBPASS_CONTENTS_INLINE;
    buffer->graphics_inherit = {};
    buffer->query_pool = VK_NULL_HANDLE;
    buffer->query_saw_work = false;
    buffer->conditional = 0;
}

static bool command_buffer_recording(VkCommandBuffer buffer);
static bool raster_enabled(VkDevice device); // vulkan/raster_state.inc
static bool output_enabled(VkDevice device); // vulkan/output_state.inc
static void raster_bind_pipeline(VkCommandBuffer buffer, const osvgpu_pipeline_raster &fixed);
static VkDescriptorSet find_device_descriptor_set(VkDevice device, VkDescriptorSet set);
#ifdef OSVGPU_WDDM_FIXTURE
static VkDeviceAddress descriptor_buffer_fixture_address(VkDevice device,
    VkBuffer_T *buffer);
static VKAPI_ATTR void VKAPI_CALL cmd_bind_descriptor_buffers_ext(
    VkCommandBuffer command_buffer, uint32_t buffer_count,
    const VkDescriptorBufferBindingInfoEXT *binding_infos);
static VKAPI_ATTR void VKAPI_CALL cmd_set_descriptor_buffer_offsets_ext(
    VkCommandBuffer command_buffer, VkPipelineBindPoint bind_point,
    VkPipelineLayout pipeline_layout, uint32_t first_set, uint32_t set_count,
    const uint32_t *buffer_indices, const VkDeviceSize *offsets);
#endif

static bool descriptor_dependencies_live(VkDevice device, const VkRecordedCommand &command);
static bool push_descriptor_dependencies_live(VkDevice device,
    const VkRecordedCommand &command);
static bool descriptor_payload_type(VkDescriptorType type, size_t &size);

#ifndef OSVGPU_WDDM_FIXTURE
static bool descriptor_buffer_recording_dependencies_live(VkDevice, VkCommandBuffer)
{ return true; }
#endif

static bool command_buffer_descriptor_dependencies_live(VkDevice device,
    VkCommandBuffer buffer);

#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_descriptor_allocation_failure = -1;
extern "C" void osvgpu_vulkan_fixture_fail_descriptor_allocation_after(int count)
{ fixture_descriptor_allocation_failure = count; }
static bool fixture_fail_descriptor_allocation()
{
    if (fixture_descriptor_allocation_failure == 0) return true;
    if (fixture_descriptor_allocation_failure > 0) --fixture_descriptor_allocation_failure;
    return false;
}
extern "C" VKAPI_ATTR VkDeviceAddress VKAPI_CALL
osvgpu_vulkan_fixture_register_descriptor_buffer_address(VkDevice device, VkBuffer buffer)
{
    if (!device || !buffer) return 0;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDeviceAddress address = 0;
    for (auto item = device->owned_buffers; item; item = item->next) {
        if (item == buffer) {
            address = descriptor_buffer_fixture_address(device, item);
            break;
        }
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return address;
}
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_bind_descriptor_buffers(
    VkCommandBuffer command_buffer, uint32_t count,
    const VkDescriptorBufferBindingInfoEXT *infos)
{ cmd_bind_descriptor_buffers_ext(command_buffer, count, infos); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_set_descriptor_buffer_offsets(
    VkCommandBuffer command_buffer, VkPipelineBindPoint bind_point,
    VkPipelineLayout layout, uint32_t first_set, uint32_t count,
    const uint32_t *indices, const VkDeviceSize *offsets)
{ cmd_set_descriptor_buffer_offsets_ext(command_buffer, bind_point, layout,
    first_set, count, indices, offsets); }
extern "C" bool osvgpu_vulkan_fixture_descriptor_buffer_recording_state(
    VkCommandBuffer command_buffer, uint32_t expected_bind_count,
    uint32_t expected_offset_count, bool expected_bad,
    VkPipelineLayout expected_layout, VkPipelineBindPoint expected_bind_point,
    uint32_t expected_first_set, uint32_t expected_set_count,
    const uint32_t *expected_indices, const VkDeviceSize *expected_offsets)
{
    if (!command_buffer || !command_buffer_recording(command_buffer) ||
        command_buffer->bad_command != expected_bad) return false;
    uint32_t bind_count = 0, offset_count = 0;
    for (auto command = command_buffer->commands; command; command = command->next) {
        if (command->type == osvgpu_recorded_command_type::bind_descriptor_buffers)
            ++bind_count;
        if (command->type != osvgpu_recorded_command_type::set_descriptor_buffer_offsets)
            continue;
        ++offset_count;
        if (command->pipeline_layout != expected_layout ||
            command->bind_point != expected_bind_point ||
            command->first_descriptor_buffer_set != expected_first_set ||
            command->descriptor_buffer_set_count != expected_set_count ||
            (expected_set_count && (!expected_indices || !expected_offsets ||
                std::memcmp(command->descriptor_buffer_indices, expected_indices,
                    static_cast<size_t>(expected_set_count) * sizeof(uint32_t)) ||
                std::memcmp(command->descriptor_buffer_offsets, expected_offsets,
                    static_cast<size_t>(expected_set_count) * sizeof(VkDeviceSize)))))
            return false;
    }
    return bind_count == expected_bind_count && offset_count == expected_offset_count;
}
extern "C" bool osvgpu_vulkan_fixture_descriptor_binding_state(
    VkCommandBuffer buffer, uint32_t expected_records, VkPipelineLayout layout,
    VkPipelineBindPoint bind_point, uint32_t expected_first_set,
    uint32_t expected_set_count, const VkDescriptorSet *expected_sets,
    uint32_t expected_dynamic_count, const uint32_t *expected_dynamic_offsets,
    VkPipelineBindPoint second_bind_point = VK_PIPELINE_BIND_POINT_MAX_ENUM)
{
    if (!buffer || !command_buffer_recording(buffer) ||
        (expected_set_count && !expected_sets) ||
        (expected_dynamic_count && !expected_dynamic_offsets)) return false;
    uint32_t records = 0;
    for (VkRecordedCommand *command = buffer->commands; command; command = command->next) {
        if (command->type != osvgpu_recorded_command_type::bind_descriptor_sets) continue;
        const VkPipelineBindPoint expected_bind_point =
            second_bind_point != VK_PIPELINE_BIND_POINT_MAX_ENUM && records == 1 ?
                second_bind_point : bind_point;
        ++records;
        if (command->pipeline_layout != layout ||
            command->bind_point != expected_bind_point ||
            command->first_set != expected_first_set ||
            command->descriptor_set_count != expected_set_count ||
            command->dynamic_offset_count != expected_dynamic_count ||
            (expected_set_count && std::memcmp(command->descriptor_sets, expected_sets,
                static_cast<size_t>(expected_set_count) * sizeof(VkDescriptorSet))) ||
            (expected_dynamic_count && std::memcmp(command->dynamic_offsets,
                expected_dynamic_offsets, static_cast<size_t>(expected_dynamic_count) *
                    sizeof(uint32_t)))) return false;
        AcquireSRWLockShared(&buffer->owner->sync_lock);
        const bool live = descriptor_dependencies_live(buffer->owner, *command);
        ReleaseSRWLockShared(&buffer->owner->sync_lock);
        if (!live) return false;
    }
    return records == expected_records;
}

extern "C" bool osvgpu_vulkan_fixture_push_descriptor_state(
    VkCommandBuffer buffer, uint32_t expected_records, VkPipelineLayout layout,
    VkPipelineBindPoint bind_point, uint32_t set_index,
    const VkWriteDescriptorSet *expected_writes, uint32_t expected_write_count)
{
    if (!buffer || !command_buffer_recording(buffer) ||
        (expected_write_count && !expected_writes)) return false;
    uint32_t records = 0;
    for (auto *command = buffer->commands; command; command = command->next) {
        if (command->type != osvgpu_recorded_command_type::push_descriptor_set) continue;
        ++records;
        if (command->pipeline_layout != layout || command->bind_point != bind_point ||
            command->descriptor_set != set_index ||
            command->push_descriptor_write_count != expected_write_count ||
            !push_descriptor_dependencies_live(buffer->owner, *command)) return false;
        uint64_t payload_offset = 0;
        for (uint32_t i = 0; i < expected_write_count; ++i) {
            const auto &actual = command->push_descriptor_writes[i];
            const auto &expected = expected_writes[i];
            size_t size = 0;
            if (!descriptor_payload_type(expected.descriptorType, size) ||
                actual.dstBinding != expected.dstBinding ||
                actual.dstArrayElement != expected.dstArrayElement ||
                actual.descriptorCount != expected.descriptorCount ||
                actual.descriptorType != expected.descriptorType) return false;
            payload_offset = (payload_offset + alignof(osvgpu_descriptor_payload) - 1) &
                ~(static_cast<uint64_t>(alignof(osvgpu_descriptor_payload)) - 1);
            const bool image_type = expected.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
                expected.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                expected.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                expected.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                expected.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
            const bool texel_type = expected.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
                expected.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
            const void *expected_data = image_type ? static_cast<const void *>(expected.pImageInfo) :
                texel_type ? static_cast<const void *>(expected.pTexelBufferView) :
                    static_cast<const void *>(expected.pBufferInfo);
            const void *actual_data = image_type ? static_cast<const void *>(actual.pImageInfo) :
                texel_type ? static_cast<const void *>(actual.pTexelBufferView) :
                    static_cast<const void *>(actual.pBufferInfo);
            if (!expected_data || !actual_data || std::memcmp(actual_data, expected_data,
                static_cast<size_t>(expected.descriptorCount) * size)) return false;
            payload_offset += static_cast<uint64_t>(expected.descriptorCount) * size;
        }
    }
    return records == expected_records;
}

extern "C" bool osvgpu_vulkan_fixture_push_descriptor_stage_state(
    VkCommandBuffer buffer, uint32_t expected_records,
    VkShaderStageFlags expected_stage_flags)
{
    if (!buffer || !command_buffer_recording(buffer)) return false;
    uint32_t records = 0;
    VkShaderStageFlags stages = 0;
    for (auto *command = buffer->commands; command; command = command->next) {
        if (command->type != osvgpu_recorded_command_type::push_descriptor_set) continue;
        ++records;
        stages |= command->push_descriptor_stage_flags;
    }
    return records == expected_records && stages == expected_stage_flags;
}
#endif

static bool valid_object_allocator(const VkAllocationCallbacks *allocator)
{
    return !allocator || (allocator->pfnAllocation && allocator->pfnFree);
}

static bool valid_pipeline_cache_allocator(const VkAllocationCallbacks *allocator);

static bool layout_allocator_valid(const VkAllocationCallbacks *allocator)
{
    return valid_pipeline_cache_allocator(allocator);
}

static bool layout_destroy_allocator_valid(bool has_explicit_allocator,
    const VkAllocationCallbacks *provided)
{
    // Vulkan's valid-usage contract requires the destroy allocator to be
    // compatible with the create allocator. Compatibility is about reciprocal
    // ability to free allocations, not pointer or pUserData identity, which
    // cannot be inferred by the implementation.
    return has_explicit_allocator ? provided && valid_pipeline_cache_allocator(provided) :
        provided == nullptr;
}

template <typename T>
static T *allocate_vulkan_array(const VkAllocationCallbacks *allocator, size_t count,
    VkSystemAllocationScope scope = VK_SYSTEM_ALLOCATION_SCOPE_OBJECT)
{
    if (!count || count > SIZE_MAX / sizeof(T)) return nullptr;
    const size_t bytes = count * sizeof(T);
    void *storage = allocator
        ? allocator->pfnAllocation(allocator->pUserData, bytes, alignof(T), scope)
        : std::malloc(bytes);
    return static_cast<T *>(storage);
}

template <typename T>
static void free_vulkan_array(T *array, const VkAllocationCallbacks &allocator)
{
    if (!array) return;
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, array);
    else std::free(array);
}
static void unlink_memory(VkDevice device, VkDeviceMemory memory)
{
    if (!device || !memory) return;
    auto **link = &device->memories;
    while (*link && *link != memory) link = &(*link)->next;
    if (*link == memory) *link = memory->next;
    memory->next = nullptr;
}

// The caller holds device->sync_lock. Keeping accounting charged until backing
// is physically released prevents concurrent reservations from exceeding the
// advertised heap while a free is in progress.
static bool detach_memory_if_unused_locked(VkDevice device, VkDeviceMemory memory)
{
    if (!device || !memory || memory->owner != device || !memory->freed ||
        memory->buffer_refs || memory->image_refs)
        return false;
    unlink_memory(device, memory);
    memory->owner = nullptr;
    return true;
}

static void finish_memory_operation(VkDevice device)
{
    if (!device) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->memory_operations_in_flight)
        --device->memory_operations_in_flight;
    WakeAllConditionVariable(&device->sync_changed);
    ReleaseSRWLockExclusive(&device->sync_lock);
}

#include "vulkan/memory_info.inc"

static void release_memory_object(VkDevice accounting_device,
    VkDeviceMemory memory, bool account_bytes, bool tracked_operation)
{
    if (!memory) return;
    const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(memory));
    if (accounting_device)
        debug_utils_clear_object_metadata(accounting_device,
            VK_OBJECT_TYPE_DEVICE_MEMORY, key);
    if (memory->backing && memory->owns_backing)
        VirtualFree(memory->backing, 0, MEM_RELEASE);
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (memory->shared_texture) CloseHandle(memory->shared_texture);
#endif
    if (account_bytes && accounting_device) {
        AcquireSRWLockExclusive(&accounting_device->sync_lock);
        const VkDeviceSize held = accounting_device->allocated_memory_bytes;
        if (memory->committed_size <= accounting_device->allocated_memory_bytes)
            accounting_device->allocated_memory_bytes -= memory->committed_size;
        else
            accounting_device->allocated_memory_bytes = 0;
        osvgpu_process_memory_bytes -= held - accounting_device->allocated_memory_bytes;
        ReleaseSRWLockExclusive(&accounting_device->sync_lock);
    }
    free_vulkan_object(memory, memory->allocator);
    if (tracked_operation) finish_memory_operation(accounting_device);
}

static void release_memory_reference(VkDevice device, VkDeviceMemory memory,
    bool image_reference)
{
    if (!memory) return;
    bool dispose = false;
    bool account_bytes = false;
    bool tracked_operation = false;
    VkDevice metadata_device = nullptr;
    if (device) {
        AcquireSRWLockExclusive(&device->sync_lock);
        if (memory->owner == device) {
            uint32_t &refs = image_reference ? memory->image_refs : memory->buffer_refs;
            if (refs) --refs;
            if (detach_memory_if_unused_locked(device, memory)) {
                dispose = true;
                account_bytes = true;
                tracked_operation = true;
                metadata_device = device;
                ++device->memory_operations_in_flight;
            }
        } else if (!memory->owner) {
            uint32_t &refs = image_reference ? memory->image_refs : memory->buffer_refs;
            if (refs) --refs;
            dispose = memory->freed && !memory->buffer_refs && !memory->image_refs;
        }
        ReleaseSRWLockExclusive(&device->sync_lock);
    } else {
        // Device teardown has detached retained objects from the registry. Such
        // objects are only reachable through serialized pending-buffer retries.
        uint32_t &refs = image_reference ? memory->image_refs : memory->buffer_refs;
        if (refs) --refs;
        dispose = memory->freed && !memory->buffer_refs && !memory->image_refs;
    }
    if (dispose)
        release_memory_object(metadata_device, memory, account_bytes, tracked_operation);
}

static void release_buffer_object(VkBuffer buffer)
{
    if (!buffer) return;
    VkDeviceMemory memory = buffer->memory;
    VkDevice device = buffer->owner;
    const VkAllocationCallbacks allocator = buffer->allocator;
    free_vulkan_object(buffer, allocator);
    release_memory_reference(device, memory, false);
}

static void retry_pending_buffer_destroys(osvgpu_transfer_owner *owner)
{
    if (!owner) return;
    auto **link = &owner->pending_buffers;
    while (*link) {
        VkBuffer buffer = *link;
        const NTSTATUS status = destroy_vulkan_buffer_backing(owner->backend.device, buffer, buffer->allocation);
        if (status != STATUS_SUCCESS) {
            link = &buffer->next;
            continue;
        }
        *link = buffer->next;
        buffer->allocation = 0;
        release_buffer_object(buffer);
    }
}

static void defer_staging_destroy(osvgpu_transfer_owner *owner, osvgpu_pending_staging *staging)
{
    AcquireSRWLockExclusive(&owner->staging_lock);
    staging->next = owner->pending_staging;
    owner->pending_staging = staging;
    ReleaseSRWLockExclusive(&owner->staging_lock);
}

static void retry_pending_staging(osvgpu_transfer_owner *owner)
{
    if (!owner) return;
    AcquireSRWLockExclusive(&owner->staging_lock);
    auto *batch = owner->pending_staging;
    owner->pending_staging = nullptr;
    ReleaseSRWLockExclusive(&owner->staging_lock);
    while (batch) {
        auto *staging = batch;
        batch = batch->next;
        if (osvgpu_destroy_wddm_buffer(owner->backend.device,
                staging->allocation, transfer_calls()) != STATUS_SUCCESS) {
            defer_staging_destroy(owner, staging);
            continue;
        }
        VirtualFree(staging->backing, 0, MEM_RELEASE);
        std::free(staging);
    }
}

static void retry_device_buffer_destroys(VkDevice device)
{
    VkBuffer candidates = VK_NULL_HANDLE;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (VkBuffer buffer = device->owned_buffers; buffer; buffer = buffer->next) {
        if (!buffer->destroy_requested || !buffer->allocation || buffer->pending_uses ||
            buffer->view_refs || buffer->destroying) continue;
        buffer->destroying = true;
        buffer->retry_next = candidates;
        candidates = buffer;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (candidates) {
        VkBuffer buffer = candidates;
        candidates = buffer->retry_next;
        buffer->retry_next = VK_NULL_HANDLE;
        const NTSTATUS status = destroy_vulkan_buffer_backing(
            device->transfer->backend.device, buffer, buffer->allocation);
        if (status != STATUS_SUCCESS) {
            AcquireSRWLockExclusive(&device->sync_lock);
            buffer->destroying = false;
            ReleaseSRWLockExclusive(&device->sync_lock);
            continue;
        }
        AcquireSRWLockExclusive(&device->sync_lock);
        auto **link = &device->owned_buffers;
        while (*link && *link != buffer) link = &(*link)->next;
        if (*link == buffer) *link = buffer->next;
        buffer->next = VK_NULL_HANDLE;
        buffer->allocation = 0;
        buffer->live = false;
        buffer->destroying = false;
        ReleaseSRWLockExclusive(&device->sync_lock);
        debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_BUFFER,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer)));
        release_buffer_object(buffer);
    }
}

static void retry_pending_transfers()
{
    AcquireSRWLockExclusive(&pending_transfer_lock);
    auto **link = &pending_transfers;
    while (*link) {
        auto *owner = *link;
        retry_pending_buffer_destroys(owner);
        retry_pending_staging(owner);
        if (!owner->pending_buffers && !owner->pending_staging)
            osvgpu_cleanup_wddm_probe(owner->backend, transfer_calls());
        if (owner->backend.pending() || owner->pending_buffers || owner->pending_staging) {
            link = &owner->next;
        } else {
            *link = owner->next;
            std::free(owner);
        }
    }
    ReleaseSRWLockExclusive(&pending_transfer_lock);
}

static void retire_transfer(osvgpu_transfer_owner *owner)
{
    if (!owner) return;
    retry_pending_buffer_destroys(owner);
    retry_pending_staging(owner);
    if (!owner->pending_buffers && !owner->pending_staging)
        osvgpu_cleanup_wddm_probe(owner->backend, transfer_calls());
    if (!owner->backend.pending() && !owner->pending_buffers && !owner->pending_staging) {
        std::free(owner);
        return;
    }
    // A failed teardown survives the Vulkan handle and its caller allocator.
    // create_device retained the ICD before any KMT handle could open.
    AcquireSRWLockExclusive(&pending_transfer_lock);
    owner->next = pending_transfers;
    pending_transfers = owner;
    ReleaseSRWLockExclusive(&pending_transfer_lock);
}
#endif

// Interface 6 introduces the Windows LUID callback. Interface 7 also
// permits discovery of the loader ABI functions through ICD GIPA.
#ifdef _WIN32
static constexpr uint32_t min_interface = 6;
#else
static constexpr uint32_t min_interface = 5;
#endif
static constexpr uint32_t max_interface = 7;
static constexpr VkDeviceSize osvgpu_memory_heap_bytes = 1ull << 30;
static constexpr uint32_t osvgpu_large_storage_buffer_bytes = 128u << 20;
static constexpr uint32_t osvgpu_large_storage_features =
    OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE | OSVGPU_UMD_FEATURE3_FULL_CUBE_BACKING;
static constexpr VkDeviceSize osvgpu_page_bytes = 4096;
static constexpr uint32_t osvgpu_max_memory_allocations = 4096;
static constexpr uint32_t osvgpu_max_sampler_allocations = 4000;
static constexpr uint8_t osvgpu_pipeline_cache_uuid[VK_UUID_SIZE] = {
    0x6f, 0x73, 0x76, 0x67, 0x70, 0x75, 0x2d, 0x76,
    0x6b, 0x2d, 0x63, 0x61, 0x63, 0x68, 0x65, 0x01
};
static_assert(sizeof(VkPipelineCacheHeaderVersionOne) == 32,
    "Vulkan pipeline cache v1 header must be 32 bytes");

extern "C" ICD_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version)
{
    if (!version || *version < min_interface)
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    if (*version > max_interface)
        *version = max_interface;
    return VK_SUCCESS;
}

// The API version the physical device reports. Command lookup that depends on
// the version (vulkan/dynamic_state.inc) uses the same value. Only a fixture
// build may report another one.
#ifdef OSVGPU_FIXTURE_DEVICE_API_VERSION
#ifndef OSVGPU_WDDM_FIXTURE
#error "OSVGPU_FIXTURE_DEVICE_API_VERSION is only for fixture builds"
#endif
static constexpr uint32_t osvgpu_device_api_version = OSVGPU_FIXTURE_DEVICE_API_VERSION;
#elif defined(OSVGPU_RECORDING_FIXTURE)
static constexpr uint32_t osvgpu_device_api_version = VK_API_VERSION_1_4;
#else
static constexpr uint32_t osvgpu_device_api_version = VK_API_VERSION_1_0;
#endif

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_instance_version(uint32_t *version)
{
    *version = VK_API_VERSION_1_0;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_instance_extensions(
    const char *layer, uint32_t *count, VkExtensionProperties *out)
{
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    if (layer)
        return VK_ERROR_LAYER_NOT_PRESENT;
    static const VkExtensionProperties extensions[] = {
        {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_SPEC_VERSION},
        {VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME,
            VK_KHR_DEVICE_GROUP_CREATION_SPEC_VERSION},
        {VK_NV_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
            VK_NV_EXTERNAL_MEMORY_CAPABILITIES_SPEC_VERSION},
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        {VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
            VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_SPEC_VERSION},
        {VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,
            VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_SPEC_VERSION},
#endif
#ifndef OSVGPU_DEBUG_REPORT_MUTED_FIXTURE
        {VK_EXT_DEBUG_REPORT_EXTENSION_NAME, VK_EXT_DEBUG_REPORT_SPEC_VERSION},
#endif
#ifdef _WIN32
        {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_SURFACE_SPEC_VERSION},
        {VK_KHR_WIN32_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_SPEC_VERSION},
#ifdef OSVGPU_GDI_PRESENT
        {VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, VK_KHR_GET_SURFACE_CAPABILITIES_2_SPEC_VERSION},
#endif
        {VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_SPEC_VERSION},
        {VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_SPEC_VERSION},
#endif
    };
    constexpr uint32_t extension_count = static_cast<uint32_t>(std::size(extensions));
    if (!out) {
        *count = extension_count;
        return VK_SUCCESS;
    }
    const uint32_t capacity = *count;
    const uint32_t written = capacity < extension_count ? capacity : extension_count;
    for (uint32_t i = 0; i < written; ++i) out[i] = extensions[i];
    *count = written;
    return written < extension_count ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_instance_layers(
    uint32_t *count, VkLayerProperties *)
{
    *count = 0;
    return VK_SUCCESS;
}

static constexpr VkDebugUtilsMessageSeverityFlagsEXT supported_debug_utils_severities =
    VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT |
    VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
    VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
    VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
static constexpr VkDebugUtilsMessageTypeFlagsEXT supported_debug_utils_types =
    VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
    VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
    VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;

#ifdef _WIN32
static void *debug_utils_allocate(VkDevice device, size_t size, size_t alignment)
{
    const auto &allocator = device->allocator;
    return allocator.pfnAllocation ? allocator.pfnAllocation(allocator.pUserData,
        size, alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) : std::malloc(size);
}

static void debug_utils_free(VkDevice device, void *storage)
{
    if (!storage) return;
    const auto &allocator = device->allocator;
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, storage);
    else std::free(storage);
}

template <typename T>
static uint64_t debug_utils_handle_key(T handle)
{
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
}

static bool debug_utils_object_owned(VkDevice device, VkObjectType type, uint64_t key)
{
    if (!device || !key) return false;
    switch (type) {
    case VK_OBJECT_TYPE_DEVICE: return key == debug_utils_handle_key(device);
    case VK_OBJECT_TYPE_QUEUE: return key == debug_utils_handle_key(&device->queue);
    // Other threads may create, destroy and use their own pools while these
    // run. The caller holds sync_lock, which orders before command_pool_lock.
    case VK_OBJECT_TYPE_COMMAND_POOL: {
        bool owned = false;
        AcquireSRWLockShared(&device->command_pool_lock);
        for (VkCommandPool p = device->command_pools; p && !owned; p = p->next)
            owned = key == debug_utils_handle_key(p) && p->live;
        ReleaseSRWLockShared(&device->command_pool_lock);
        return owned;
    }
    case VK_OBJECT_TYPE_COMMAND_BUFFER: {
        bool owned = false;
        AcquireSRWLockShared(&device->command_pool_lock);
        for (VkCommandPool p = device->command_pools; p && !owned; p = p->next)
            for (VkCommandBuffer b = p->buffers; b && !owned; b = b->next)
                owned = key == debug_utils_handle_key(b) && b->live;
        ReleaseSRWLockShared(&device->command_pool_lock);
        return owned;
    }
    case VK_OBJECT_TYPE_BUFFER:
        for (VkBuffer b = device->owned_buffers; b; b = b->next)
            if (key == debug_utils_handle_key(b)) return b->live && !b->destroy_requested;
        return false;
    case VK_OBJECT_TYPE_IMAGE:
        for (VkImage i = device->images; i; i = i->next)
            if (key == debug_utils_handle_key(i)) return i->live;
        return false;
    case VK_OBJECT_TYPE_DEVICE_MEMORY:
        for (VkDeviceMemory m = device->memories; m; m = m->next)
            if (key == debug_utils_handle_key(m)) return !m->freed;
        return false;
    case VK_OBJECT_TYPE_FENCE:
        for (VkFence f = device->fences; f; f = f->next)
            if (key == debug_utils_handle_key(f)) return true;
        return false;
    case VK_OBJECT_TYPE_SEMAPHORE:
        for (VkSemaphore s = device->semaphores; s; s = s->next)
            if (key == debug_utils_handle_key(s)) return true;
        return false;
    case VK_OBJECT_TYPE_EVENT:
        for (VkEvent e = device->events; e; e = e->next)
            if (key == debug_utils_handle_key(e)) return true;
        return false;
    case VK_OBJECT_TYPE_QUERY_POOL:
        return owns_query_pool(device, key);
    case VK_OBJECT_TYPE_SHADER_MODULE:
        for (VkShaderModule m = device->shader_modules; m; m = m->next)
            if (key == debug_utils_handle_key(m)) return true;
        return false;
    case VK_OBJECT_TYPE_SAMPLER:
        for (VkSampler sampler = device->samplers; sampler; sampler = sampler->next)
            if (key == debug_utils_handle_key(sampler)) return true;
        return false;
    case VK_OBJECT_TYPE_PIPELINE_CACHE:
        for (VkPipelineCache c = device->pipeline_caches; c; c = c->next)
            if (key == debug_utils_handle_key(c)) return c->owner == device;
        return false;
    default: return false;
    }
}

// Object types debug_utils_object_owned can verify. Annotations on any other
// type are accepted and dropped: nothing in the driver reads them back.
static bool debug_utils_object_tracked(VkObjectType type)
{
    switch (type) {
    case VK_OBJECT_TYPE_DEVICE: case VK_OBJECT_TYPE_QUEUE:
    case VK_OBJECT_TYPE_COMMAND_POOL: case VK_OBJECT_TYPE_COMMAND_BUFFER:
    case VK_OBJECT_TYPE_BUFFER: case VK_OBJECT_TYPE_IMAGE:
    case VK_OBJECT_TYPE_DEVICE_MEMORY: case VK_OBJECT_TYPE_FENCE:
    case VK_OBJECT_TYPE_SEMAPHORE: case VK_OBJECT_TYPE_EVENT:
    case VK_OBJECT_TYPE_SHADER_MODULE: case VK_OBJECT_TYPE_SAMPLER:
    case VK_OBJECT_TYPE_PIPELINE_CACHE: case VK_OBJECT_TYPE_QUERY_POOL: return true;
    default: return false;
    }
}

static VkDebugUtilsObjectMetadata_T *debug_utils_find_metadata(VkDevice device,
    VkObjectType type, uint64_t key)
{
    for (auto *item = device->debug_utils_metadata; item; item = item->next)
        if (item->type == type && item->handle == key) return item;
    return nullptr;
}

static void debug_utils_free_metadata(VkDevice device, VkDebugUtilsObjectMetadata_T *item)
{
    if (item->name) debug_utils_free(device, item->name);
    while (item->tags) {
        auto *tag = item->tags;
        item->tags = tag->next;
        debug_utils_free(device, tag->bytes);
        debug_utils_free(device, tag);
    }
    debug_utils_free(device, item);
}

[[maybe_unused]] static VkResult VKAPI_CALL set_debug_utils_object_name(VkDevice device,
    const VkDebugUtilsObjectNameInfoEXT *info)
{
    if (!device || !device->physical || !device->physical->instance->debug_utils_enabled ||
        !info || info->sType != VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT ||
        info->pNext || info->objectType == VK_OBJECT_TYPE_UNKNOWN || !info->objectHandle)
        return VK_ERROR_VALIDATION_FAILED_EXT;
    const auto key = info->objectHandle;
    if (!debug_utils_object_tracked(info->objectType)) return VK_SUCCESS;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (!debug_utils_object_owned(device, info->objectType, key)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_VALIDATION_FAILED_EXT;
    }
    auto *item = debug_utils_find_metadata(device, info->objectType, key);
    const bool remove = !info->pObjectName || !info->pObjectName[0];
    char *copy = nullptr;
    if (!remove) {
        const size_t length = std::strlen(info->pObjectName);
        if (length == SIZE_MAX) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        copy = static_cast<char *>(debug_utils_allocate(device, length + 1, alignof(char)));
        if (!copy) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        std::memcpy(copy, info->pObjectName, length + 1);
    }
    if (!item && !remove) {
        item = static_cast<VkDebugUtilsObjectMetadata_T *>(debug_utils_allocate(device,
            sizeof(*item), alignof(VkDebugUtilsObjectMetadata_T)));
        if (!item) {
            debug_utils_free(device, copy);
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        new (item) VkDebugUtilsObjectMetadata_T{};
        item->type = info->objectType;
        item->handle = key;
        item->next = device->debug_utils_metadata;
        device->debug_utils_metadata = item;
    }
    if (item) {
        if (item->name) debug_utils_free(device, item->name);
        item->name = copy;
        if (remove && !item->tags) {
            auto **link = &device->debug_utils_metadata;
            while (*link && *link != item) link = &(*link)->next;
            if (*link) *link = item->next;
            debug_utils_free(device, item);
        }
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

[[maybe_unused]] static VkResult VKAPI_CALL set_debug_utils_object_tag(VkDevice device,
    const VkDebugUtilsObjectTagInfoEXT *info)
{
    if (!device || !device->physical || !device->physical->instance->debug_utils_enabled ||
        !info || info->sType != VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_TAG_INFO_EXT ||
        info->pNext || info->objectType == VK_OBJECT_TYPE_UNKNOWN || !info->objectHandle ||
        (info->tagSize && !info->pTag)) return VK_ERROR_VALIDATION_FAILED_EXT;
    const auto key = info->objectHandle;
    if (!debug_utils_object_tracked(info->objectType)) return VK_SUCCESS;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (!debug_utils_object_owned(device, info->objectType, key)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_VALIDATION_FAILED_EXT;
    }
    auto *item = debug_utils_find_metadata(device, info->objectType, key);
    auto **tag_link = item ? &item->tags : nullptr;
    while (tag_link && *tag_link && (*tag_link)->tag_name != info->tagName)
        tag_link = &(*tag_link)->next;
    if (!info->tagSize) {
        if (tag_link && *tag_link) {
            auto *old = *tag_link;
            *tag_link = old->next;
            debug_utils_free(device, old->bytes);
            debug_utils_free(device, old);
        }
        if (item && !item->name && !item->tags) {
            auto **link = &device->debug_utils_metadata;
            while (*link && *link != item) link = &(*link)->next;
            if (*link) *link = item->next;
            debug_utils_free(device, item);
        }
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_SUCCESS;
    }
    void *copy = debug_utils_allocate(device, info->tagSize, alignof(uint64_t));
    if (!copy) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    std::memcpy(copy, info->pTag, info->tagSize);
    if (!item) {
        item = static_cast<VkDebugUtilsObjectMetadata_T *>(debug_utils_allocate(device,
            sizeof(*item), alignof(VkDebugUtilsObjectMetadata_T)));
        if (!item) {
            debug_utils_free(device, copy);
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        new (item) VkDebugUtilsObjectMetadata_T{};
        item->type = info->objectType;
        item->handle = key;
        item->next = device->debug_utils_metadata;
        device->debug_utils_metadata = item;
        tag_link = &item->tags;
    }
    if (*tag_link) {
        auto *tag = *tag_link;
        debug_utils_free(device, tag->bytes);
        tag->bytes = copy;
        tag->size = info->tagSize;
    } else {
        auto *tag = static_cast<VkDebugUtilsObjectTag_T *>(debug_utils_allocate(device,
            sizeof(VkDebugUtilsObjectTag_T), alignof(VkDebugUtilsObjectTag_T)));
        if (!tag) {
            debug_utils_free(device, copy);
            if (!item->name && !item->tags) {
                auto **item_link = &device->debug_utils_metadata;
                while (*item_link && *item_link != item) item_link = &(*item_link)->next;
                if (*item_link) *item_link = item->next;
                debug_utils_free(device, item);
            }
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        new (tag) VkDebugUtilsObjectTag_T{};
        tag->tag_name = info->tagName;
        tag->size = info->tagSize;
        tag->bytes = copy;
        tag->next = item->tags;
        item->tags = tag;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static void debug_utils_clear_object_metadata(VkDevice device, VkObjectType type,
    uint64_t key)
{
    if (!device) return;
    // Every caller is retiring the handle, so its private data goes too.
    private_data_forget(device, type, key);
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->debug_utils_metadata;
    while (*link && ((*link)->type != type || (*link)->handle != key))
        link = &(*link)->next;
    VkDebugUtilsObjectMetadata_T *item = nullptr;
    if (*link) {
        item = *link;
        *link = item->next;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    // User allocator callbacks must not run under the device registry lock.
    if (item) debug_utils_free_metadata(device, item);
}

static bool debug_utils_device_enabled(VkDevice device)
{
    return device && device->physical && device->physical->instance &&
        device->physical->instance->debug_utils_enabled;
}

static bool valid_debug_utils_label_info(const VkDebugUtilsLabelEXT *info)
{
    return info && info->sType == VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT &&
        !info->pNext && info->pLabelName;
}

static constexpr uint32_t max_active_queue_debug_labels = 128;

static void suppress_queue_debug_label(VkQueue queue)
{
    if (queue->debug_label_suppressed_depth != UINT64_MAX)
        ++queue->debug_label_suppressed_depth;
}

// Copies a label into the device allocator without linking it to the queue.
static VkDebugUtilsLabelRecord_T *copy_queue_debug_label(VkQueue queue,
    const VkDebugUtilsLabelEXT *info, osvgpu_debug_label_action action)
{
    const size_t name_bytes = std::strlen(info->pLabelName) + 1;
    if (name_bytes > SIZE_MAX - sizeof(VkDebugUtilsLabelRecord_T)) return nullptr;
    const size_t bytes = sizeof(VkDebugUtilsLabelRecord_T) + name_bytes;
    auto *record = static_cast<VkDebugUtilsLabelRecord_T *>(debug_utils_allocate(
        queue->owner, bytes, alignof(VkDebugUtilsLabelRecord_T)));
    if (!record) return nullptr;
    new (record) VkDebugUtilsLabelRecord_T{};
    record->action = action;
    record->name = reinterpret_cast<char *>(record + 1);
    std::memcpy(record->name, info->pLabelName, name_bytes);
    std::memcpy(record->color, info->color, sizeof(record->color));
    return record;
}

static VkDebugUtilsLabelRecord_T *allocate_queue_debug_label(VkQueue queue,
    const VkDebugUtilsLabelEXT *info)
{
    auto *record = copy_queue_debug_label(queue, info, osvgpu_debug_label_action::begin);
    if (!record) return nullptr;
    record->parent = queue->debug_label_stack;
    queue->debug_label_stack = record;
    ++queue->debug_label_depth;
    return record;
}

static void release_queue_inserted_label(VkQueue queue)
{
    debug_utils_free(queue->owner, queue->debug_label_inserted);
    queue->debug_label_inserted = nullptr;
}

static VkDebugUtilsLabelRecord_T *allocate_command_debug_label(VkCommandBuffer buffer,
    const VkDebugUtilsLabelEXT *info, osvgpu_debug_label_action action)
{
    auto *record = static_cast<VkDebugUtilsLabelRecord_T *>(allocate_command_storage(
        buffer->pool, sizeof(VkDebugUtilsLabelRecord_T), alignof(VkDebugUtilsLabelRecord_T)));
    if (!record) return nullptr;
    new (record) VkDebugUtilsLabelRecord_T{};
    record->action = action;
    if (info) {
        const size_t bytes = std::strlen(info->pLabelName) + 1;
        record->name = static_cast<char *>(allocate_command_storage(buffer->pool, bytes,
            alignof(char)));
        if (!record->name) {
            record->~VkDebugUtilsLabelRecord_T();
            free_command_storage(buffer->pool, record);
            return nullptr;
        }
        std::memcpy(record->name, info->pLabelName, bytes);
        std::memcpy(record->color, info->color, sizeof(record->color));
    }
    record->parent = buffer->debug_label_stack;
    if (buffer->debug_label_tail) buffer->debug_label_tail->next = record;
    else buffer->debug_label_head = record;
    buffer->debug_label_tail = record;
    if (action == osvgpu_debug_label_action::begin) buffer->debug_label_stack = record;
    else if (action == osvgpu_debug_label_action::end && buffer->debug_label_stack)
        buffer->debug_label_stack = buffer->debug_label_stack->parent;
    return record;
}

static void clear_queue_debug_labels(VkQueue queue)
{
    if (!queue || !queue->owner) return;
    release_queue_inserted_label(queue);
    while (queue->debug_label_stack) {
        auto *record = queue->debug_label_stack;
        queue->debug_label_stack = record->parent;
        debug_utils_free(queue->owner, record);
    }
    queue->debug_label_depth = 0;
    queue->debug_label_suppressed_depth = 0;
}

static void clear_command_buffer_debug_labels(VkCommandBuffer buffer)
{
    if (!buffer || !buffer->pool) return;
    while (buffer->debug_label_head) {
        auto *record = buffer->debug_label_head;
        buffer->debug_label_head = record->next;
        free_command_storage(buffer->pool, record->name);
        record->~VkDebugUtilsLabelRecord_T();
        free_command_storage(buffer->pool, record);
    }
    buffer->debug_label_tail = buffer->debug_label_stack = nullptr;
    buffer->debug_label_suppressed_depth = 0;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkQueueBeginDebugUtilsLabelEXT(
    VkQueue queue, const VkDebugUtilsLabelEXT *info)
{
    if (!queue || !queue->owner || !debug_utils_device_enabled(queue->owner) ||
        !valid_debug_utils_label_info(info)) return;
    release_queue_inserted_label(queue);
    if (queue->debug_label_suppressed_depth ||
        queue->debug_label_depth >= max_active_queue_debug_labels ||
        !allocate_queue_debug_label(queue, info))
        suppress_queue_debug_label(queue);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkQueueEndDebugUtilsLabelEXT(VkQueue queue)
{
    if (!queue || !queue->owner || !debug_utils_device_enabled(queue->owner)) return;
    release_queue_inserted_label(queue);
    if (queue->debug_label_suppressed_depth) {
        --queue->debug_label_suppressed_depth;
        return;
    }
    if (!queue->debug_label_stack) return;
    auto *record = queue->debug_label_stack;
    queue->debug_label_stack = record->parent;
    if (queue->debug_label_depth) --queue->debug_label_depth;
    debug_utils_free(queue->owner, record);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkQueueInsertDebugUtilsLabelEXT(
    VkQueue queue, const VkDebugUtilsLabelEXT *info)
{
    if (!queue || !queue->owner || !debug_utils_device_enabled(queue->owner) ||
        !valid_debug_utils_label_info(info)) return;
    // At most one inserted label is retained, so insertions cannot accumulate.
    // The command returns void; without memory the annotation is dropped.
    release_queue_inserted_label(queue);
    queue->debug_label_inserted =
        copy_queue_debug_label(queue, info, osvgpu_debug_label_action::insert);
}

static void fail_command_label_recording(VkCommandBuffer buffer)
{
    buffer->bad_command = true;
    buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkCmdBeginDebugUtilsLabelEXT(
    VkCommandBuffer buffer, const VkDebugUtilsLabelEXT *info)
{
    if (!buffer || !buffer->owner || !debug_utils_device_enabled(buffer->owner) ||
        !buffer->live || buffer->state != osvgpu_command_state::recording ||
        !valid_debug_utils_label_info(info)) return;
    if (!admit_command(buffer, osvgpu_command_class::state)) return;
    if (buffer->debug_label_suppressed_depth) {
        if (buffer->debug_label_suppressed_depth != UINT64_MAX)
            ++buffer->debug_label_suppressed_depth;
        return;
    }
    if (!allocate_command_debug_label(buffer, info, osvgpu_debug_label_action::begin)) {
        fail_command_label_recording(buffer);
        buffer->debug_label_suppressed_depth = 1;
    }
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkCmdEndDebugUtilsLabelEXT(
    VkCommandBuffer buffer)
{
    if (!buffer || !buffer->owner || !debug_utils_device_enabled(buffer->owner) ||
        !buffer->live || buffer->state != osvgpu_command_state::recording) return;
    if (!admit_command(buffer, osvgpu_command_class::state)) return;
    if (buffer->debug_label_suppressed_depth) {
        --buffer->debug_label_suppressed_depth;
        return;
    }
    // With no region open here, a primary ends one begun earlier on its queue,
    // which is valid (VUID-vkCmdEndDebugUtilsLabelEXT-commandBuffer-01912). A
    // secondary may only end its own (01913), so that call is dropped.
    if (!buffer->debug_label_stack && buffer->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY) return;
    auto *parent = buffer->debug_label_stack ? buffer->debug_label_stack->parent : nullptr;
    if (!allocate_command_debug_label(buffer, nullptr, osvgpu_debug_label_action::end)) {
        buffer->debug_label_stack = parent;
        fail_command_label_recording(buffer);
    }
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkCmdInsertDebugUtilsLabelEXT(
    VkCommandBuffer buffer, const VkDebugUtilsLabelEXT *info)
{
    if (!buffer || !buffer->owner || !debug_utils_device_enabled(buffer->owner) ||
        !buffer->live || buffer->state != osvgpu_command_state::recording ||
        !valid_debug_utils_label_info(info)) return;
    if (!admit_command(buffer, osvgpu_command_class::state)) return;
    if (!allocate_command_debug_label(buffer, info, osvgpu_debug_label_action::insert))
        fail_command_label_recording(buffer);
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" ICD_EXPORT VkResult WINAPI osvgpu_vulkan_fixture_set_debug_utils_object_name(
    VkDevice device, const VkDebugUtilsObjectNameInfoEXT *info)
{ return set_debug_utils_object_name(device, info); }
extern "C" ICD_EXPORT VkResult WINAPI osvgpu_vulkan_fixture_set_debug_utils_object_tag(
    VkDevice device, const VkDebugUtilsObjectTagInfoEXT *info)
{ return set_debug_utils_object_tag(device, info); }
extern "C" ICD_EXPORT bool WINAPI osvgpu_vulkan_fixture_copy_debug_utils_object_name(
    VkDevice device, VkObjectType type, uint64_t handle, char *output, size_t *size)
{
    if (!device || !size) return false;
    AcquireSRWLockShared(&device->sync_lock);
    auto *item = debug_utils_find_metadata(device, type, handle);
    if (!item || !item->name) { ReleaseSRWLockShared(&device->sync_lock); return false; }
    const size_t required = std::strlen(item->name) + 1;
    if (!output || *size < required) { *size = required; ReleaseSRWLockShared(&device->sync_lock); return false; }
    std::memcpy(output, item->name, required);
    *size = required;
    ReleaseSRWLockShared(&device->sync_lock);
    return true;
}
extern "C" ICD_EXPORT bool WINAPI osvgpu_vulkan_fixture_copy_debug_utils_object_tag(
    VkDevice device, VkObjectType type, uint64_t handle, uint64_t tag_name,
    void *output, size_t *size)
{
    if (!device || !size) return false;
    AcquireSRWLockShared(&device->sync_lock);
    auto *item = debug_utils_find_metadata(device, type, handle);
    auto *tag = item ? item->tags : nullptr;
    while (tag && tag->tag_name != tag_name) tag = tag->next;
    if (!tag) { ReleaseSRWLockShared(&device->sync_lock); return false; }
    if (!output || *size < tag->size) { *size = tag->size; ReleaseSRWLockShared(&device->sync_lock); return false; }
    std::memcpy(output, tag->bytes, tag->size);
    *size = tag->size;
    ReleaseSRWLockShared(&device->sync_lock);
    return true;
}
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_queue_begin_label(
    VkQueue queue, const VkDebugUtilsLabelEXT *info)
{ vkQueueBeginDebugUtilsLabelEXT(queue, info); }
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_queue_end_label(VkQueue queue)
{ vkQueueEndDebugUtilsLabelEXT(queue); }
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_queue_insert_label(
    VkQueue queue, const VkDebugUtilsLabelEXT *info)
{ vkQueueInsertDebugUtilsLabelEXT(queue, info); }
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_cmd_begin_label(
    VkCommandBuffer buffer, const VkDebugUtilsLabelEXT *info)
{ vkCmdBeginDebugUtilsLabelEXT(buffer, info); }
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_cmd_end_label(VkCommandBuffer buffer)
{ vkCmdEndDebugUtilsLabelEXT(buffer); }
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_cmd_insert_label(
    VkCommandBuffer buffer, const VkDebugUtilsLabelEXT *info)
{ vkCmdInsertDebugUtilsLabelEXT(buffer, info); }
extern "C" ICD_EXPORT uint32_t WINAPI osvgpu_vulkan_fixture_label_stack_depth(
    VkDevice device, VkObjectType type, uint64_t handle)
{
    if (!device) return 0;
    VkDebugUtilsLabelRecord_T *stack = nullptr;
    if (type == VK_OBJECT_TYPE_QUEUE && handle == debug_utils_handle_key(&device->queue))
        return device->queue.debug_label_depth;
    if (type == VK_OBJECT_TYPE_COMMAND_BUFFER) {
        AcquireSRWLockShared(&device->command_pool_lock);
        for (VkCommandPool pool = device->command_pools; pool; pool = pool->next)
            for (VkCommandBuffer buffer = pool->buffers; buffer; buffer = buffer->next)
                if (handle == debug_utils_handle_key(buffer)) stack = buffer->debug_label_stack;
        ReleaseSRWLockShared(&device->command_pool_lock);
    }
    uint32_t depth = 0;
    while (stack && depth != UINT32_MAX) { ++depth; stack = stack->parent; }
    return depth;
}
extern "C" ICD_EXPORT uint32_t WINAPI osvgpu_vulkan_fixture_queue_label_suppressed_depth(
    VkQueue queue)
{ return queue ? static_cast<uint32_t>(queue->debug_label_suppressed_depth) : 0; }
extern "C" ICD_EXPORT uint32_t WINAPI osvgpu_vulkan_fixture_cmd_label_suppressed_depth(
    VkCommandBuffer buffer)
{ return buffer ? static_cast<uint32_t>(buffer->debug_label_suppressed_depth) : 0; }
extern "C" ICD_EXPORT bool WINAPI osvgpu_vulkan_fixture_copy_queue_active_label(
    VkQueue queue, uint32_t index, char *name, size_t *name_size, float color[4])
{
    if (!queue || !name_size) return false;
    auto *record = queue->debug_label_stack;
    while (record && index--) record = record->parent;
    if (!record) return false;
    const size_t required = std::strlen(record->name) + 1;
    if (!name || *name_size < required) { *name_size = required; return false; }
    std::memcpy(name, record->name, required);
    *name_size = required;
    if (color) std::memcpy(color, record->color, sizeof(record->color));
    return true;
}
extern "C" ICD_EXPORT bool WINAPI osvgpu_vulkan_fixture_copy_label_event(
    VkDevice device, VkObjectType type, uint64_t handle, uint32_t index,
    uint32_t *action, char *name, size_t *name_size, float color[4])
{
    if (!device || type != VK_OBJECT_TYPE_COMMAND_BUFFER || !action || !name_size)
        return false;
    VkDebugUtilsLabelRecord_T *record = nullptr;
    AcquireSRWLockShared(&device->command_pool_lock);
    for (VkCommandPool pool = device->command_pools; pool && !record; pool = pool->next)
        for (VkCommandBuffer buffer = pool->buffers; buffer; buffer = buffer->next)
            if (handle == debug_utils_handle_key(buffer)) record = buffer->debug_label_head;
    ReleaseSRWLockShared(&device->command_pool_lock);
    while (record && index--) record = record->next;
    if (!record) return false;
    *action = static_cast<uint32_t>(record->action);
    const size_t required = record->name ? std::strlen(record->name) + 1 : 0;
    if (required && (!name || *name_size < required)) { *name_size = required; return false; }
    if (required) std::memcpy(name, record->name, required);
    *name_size = required;
    if (color) std::memcpy(color, record->color, sizeof(record->color));
    return true;
}
#endif
#endif

static bool valid_debug_utils_create_info(
    const VkDebugUtilsMessengerCreateInfoEXT *info)
{
    return info && info->sType == VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT &&
        !info->flags && info->messageSeverity &&
        !(info->messageSeverity & ~supported_debug_utils_severities) &&
        info->messageType && !(info->messageType & ~supported_debug_utils_types) &&
        info->pfnUserCallback;
}

static bool valid_debug_utils_allocator(const VkAllocationCallbacks *allocator)
{
    return !allocator || (allocator->pfnAllocation && allocator->pfnReallocation &&
        allocator->pfnFree &&
        (!!allocator->pfnInternalAllocation == !!allocator->pfnInternalFree));
}

static bool debug_utils_severity_valid(VkDebugUtilsMessageSeverityFlagBitsEXT severity)
{
    return severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT ||
        severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT ||
        severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ||
        severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
}

static void dispatch_debug_utils(const VkDebugUtilsMessengerCreateInfoEXT &callback,
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT *data)
{
    if ((callback.messageSeverity & severity) && (callback.messageType & types))
        (void)callback.pfnUserCallback(severity, types, data, callback.pUserData);
}

static void dispatch_instance_debug_utils_lifecycle(VkInstance instance,
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, const char *message_id,
    int32_t message_number, const char *message)
{
    if (!instance) return;
    VkDebugUtilsMessengerCallbackDataEXT data{};
    data.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT;
    data.pMessageIdName = message_id;
    data.messageIdNumber = message_number;
    data.pMessage = message;
    for (auto *callback = instance->instance_debug_utils_callbacks; callback;
         callback = callback->next)
        dispatch_debug_utils(callback->create_info, severity,
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &data);
}

[[maybe_unused]] static VKAPI_ATTR VkResult VKAPI_CALL vkCreateDebugUtilsMessengerEXT(VkInstance instance,
    const VkDebugUtilsMessengerCreateInfoEXT *info,
    const VkAllocationCallbacks *allocator, VkDebugUtilsMessengerEXT *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!instance || !instance->debug_utils_enabled ||
        !valid_debug_utils_create_info(info) || !valid_debug_utils_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkAllocationCallbacks *effective_allocator = allocator;
    if (!effective_allocator && instance->allocator.pfnAllocation)
        effective_allocator = &instance->allocator;
    if (!valid_debug_utils_allocator(effective_allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *messenger = allocate_vulkan_object<VkDebugUtilsMessengerEXT_T>(effective_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!messenger) return VK_ERROR_OUT_OF_HOST_MEMORY;
    messenger->owner = instance;
    messenger->create_info = *info;
    messenger->create_info.pNext = nullptr;
    messenger->has_explicit_allocator = allocator != nullptr;
    if (effective_allocator) messenger->allocator = *effective_allocator;
    {
        std::lock_guard<osvgpu_shared_mutex> guard(instance->debug_utils_lock);
        messenger->next = instance->debug_utils_messengers;
        instance->debug_utils_messengers = messenger;
    }
    *out = messenger;
    return VK_SUCCESS;
}

static bool debug_utils_destroy_allocator_compatible(
    const VkDebugUtilsMessengerEXT messenger, const VkAllocationCallbacks *provided)
{
    // Compatibility is the Vulkan cross-free contract; callback identity and
    // pUserData equality cannot establish it. Storage is released through the
    // callback record captured at creation.
    return messenger->has_explicit_allocator ?
        (provided && valid_debug_utils_allocator(provided)) :
        provided == nullptr;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkDestroyDebugUtilsMessengerEXT(VkInstance instance,
    VkDebugUtilsMessengerEXT messenger, const VkAllocationCallbacks *allocator)
{
    if (!instance || !messenger || messenger->owner != instance ||
        !debug_utils_destroy_allocator_compatible(messenger, allocator))
        return;
    {
        std::lock_guard<osvgpu_shared_mutex> guard(instance->debug_utils_lock);
        auto **link = &instance->debug_utils_messengers;
        while (*link && *link != messenger) link = &(*link)->next;
        if (*link != messenger) return;
        *link = messenger->next;
    }
    const VkAllocationCallbacks effective_allocator = messenger->allocator;
    free_vulkan_object(messenger, effective_allocator);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL vkSubmitDebugUtilsMessageEXT(VkInstance instance,
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT *data)
{
    if (!instance || !instance->debug_utils_enabled ||
        !debug_utils_severity_valid(severity) || !types ||
        (types & ~supported_debug_utils_types) || !data ||
        data->sType != VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT)
        return;
    instance->debug_utils_lock.lock_shared();
    for (auto *messenger = instance->debug_utils_messengers; messenger;
         messenger = messenger->next)
        dispatch_debug_utils(messenger->create_info, severity, types, data);
    instance->debug_utils_lock.unlock_shared();
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" ICD_EXPORT VkResult WINAPI osvgpu_vulkan_fixture_create_debug_utils_messenger(
    VkInstance instance, const VkDebugUtilsMessengerCreateInfoEXT *info,
    const VkAllocationCallbacks *allocator, VkDebugUtilsMessengerEXT *out)
{
    return vkCreateDebugUtilsMessengerEXT(instance, info, allocator, out);
}
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_destroy_debug_utils_messenger(
    VkInstance instance, VkDebugUtilsMessengerEXT messenger,
    const VkAllocationCallbacks *allocator)
{
    vkDestroyDebugUtilsMessengerEXT(instance, messenger, allocator);
}
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_submit_debug_utils_message(
    VkInstance instance, VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT *data)
{
    vkSubmitDebugUtilsMessageEXT(instance, severity, types, data);
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkInstance *out)
{
#if defined(_WIN32) && defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    {
        discovery_lock_guard guard(exact_luid_lock);
        instance_creation_started = true;
    }
#endif
    bool debug_report_enabled = false;
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!info || info->sType != VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO ||
        !valid_object_allocator(allocator) ||
        (allocator && (!allocator->pfnReallocation ||
            (!!allocator->pfnInternalAllocation != !!allocator->pfnInternalFree))))
        return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t api = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : 0;
#ifdef OSVGPU_RECORDING_FIXTURE
    constexpr uint32_t max_minor = 4;
#else
    constexpr uint32_t max_minor = 0;
#endif
    if (api && (VK_API_VERSION_VARIANT(api) || VK_API_VERSION_MAJOR(api) != 1 ||
                VK_API_VERSION_MINOR(api) > max_minor))
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    if (info->enabledLayerCount)
        return VK_ERROR_LAYER_NOT_PRESENT;
    bool properties2_enabled = false;
    bool device_group_creation_enabled = false;
    bool external_memory_capabilities_enabled = false;
    bool nv_external_memory_capabilities_enabled = false;
    bool external_fence_capabilities_enabled = false;
    bool external_semaphore_capabilities_enabled = false;
    bool debug_utils_enabled = false;
    bool surface_enabled = false;
    bool win32_surface_enabled = false;
    bool headless_surface_enabled = false;
#ifdef OSVGPU_GDI_PRESENT
    bool surface_capabilities2_enabled = false;
#endif
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        if (!info->ppEnabledExtensionNames || !info->ppEnabledExtensionNames[i])
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        const char *name = info->ppEnabledExtensionNames[i];
        if (!std::strcmp(name, VK_EXT_DEBUG_REPORT_EXTENSION_NAME)) {
            debug_report_enabled = true;
            continue;
        }
        if (!std::strcmp(name, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
            properties2_enabled = true;
        else if (!std::strcmp(name, VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME))
            device_group_creation_enabled = true;
        else if (!std::strcmp(name, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME))
            external_memory_capabilities_enabled = true;
        else if (!std::strcmp(name, VK_NV_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME))
            nv_external_memory_capabilities_enabled = true;
        else if (!std::strcmp(name, VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME))
            external_fence_capabilities_enabled = true;
        else if (!std::strcmp(name, VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME))
            external_semaphore_capabilities_enabled = true;
#ifdef _WIN32
        else if (!std::strcmp(name, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
            debug_utils_enabled = true;
        else if (!std::strcmp(name, VK_KHR_SURFACE_EXTENSION_NAME))
            surface_enabled = true;
#ifdef OSVGPU_GDI_PRESENT
        else if (!std::strcmp(name, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME))
            surface_capabilities2_enabled = true;
#endif
        else if (!std::strcmp(name, VK_KHR_WIN32_SURFACE_EXTENSION_NAME))
            win32_surface_enabled = true;
        else if (!std::strcmp(name, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME))
            headless_surface_enabled = true;
#endif
        else
            return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    if (external_fence_capabilities_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if ((external_memory_capabilities_enabled || external_semaphore_capabilities_enabled) &&
        !properties2_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#else
    if (external_memory_capabilities_enabled || external_semaphore_capabilities_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
#ifdef OSVGPU_GDI_PRESENT
    if (surface_capabilities2_enabled && !surface_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
    if (info->flags)
        return VK_ERROR_INITIALIZATION_FAILED;

    const VkDebugReportCallbackCreateInfoEXT *lifecycle_info = nullptr;
    for (auto *chain = static_cast<const VkBaseInStructure *>(info->pNext); chain;
         chain = chain->pNext) {
        if (chain->sType == VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT &&
            (!debug_utils_enabled || !valid_debug_utils_create_info(
                reinterpret_cast<const VkDebugUtilsMessengerCreateInfoEXT *>(chain))))
            return VK_ERROR_INITIALIZATION_FAILED;
        if (chain->sType == VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT) {
            constexpr VkDebugReportFlagsEXT valid = VK_DEBUG_REPORT_INFORMATION_BIT_EXT |
                VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT |
                VK_DEBUG_REPORT_ERROR_BIT_EXT | VK_DEBUG_REPORT_DEBUG_BIT_EXT;
            if (!debug_report_enabled)
                return VK_ERROR_EXTENSION_NOT_PRESENT;
            const auto *report_info = reinterpret_cast<
                const VkDebugReportCallbackCreateInfoEXT *>(chain);
            if (lifecycle_info || !report_info->pfnCallback || (report_info->flags & ~valid))
                return VK_ERROR_INITIALIZATION_FAILED;
            lifecycle_info = report_info;
        }
    }

    void *storage = allocator
        ? allocator->pfnAllocation(allocator->pUserData, sizeof(VkInstance_T),
                                   alignof(VkInstance_T), VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE)
        : std::malloc(sizeof(VkInstance_T));
    if (!storage)
        return VK_ERROR_OUT_OF_HOST_MEMORY;

    auto *instance = new (storage) VkInstance_T{};
    set_loader_magic_value(instance);
    instance->debug_utils_enabled = debug_utils_enabled;
    instance->wsi.surface_enabled = surface_enabled;
    instance->wsi.win32_surface_enabled = win32_surface_enabled;
    instance->wsi.headless_surface_enabled = headless_surface_enabled;
#ifdef OSVGPU_GDI_PRESENT
    instance->wsi.surface_capabilities2_enabled = surface_capabilities2_enabled;
#endif
#ifdef _WIN32
    InitializeSRWLock(&instance->discovery_lock);
#endif
    instance->properties2_enabled = properties2_enabled;
    instance->api_version = api ? api : VK_API_VERSION_1_0;
    instance->device_group_creation_enabled = device_group_creation_enabled;
    instance->external_memory_capabilities_enabled = external_memory_capabilities_enabled;
    instance->nv_external_memory_capabilities_enabled = nv_external_memory_capabilities_enabled;
    instance->external_fence_capabilities_enabled = external_fence_capabilities_enabled;
    instance->external_semaphore_capabilities_enabled = external_semaphore_capabilities_enabled;
    if (allocator)
        instance->allocator = *allocator;
    instance->debug_report_enabled = debug_report_enabled;
    if (lifecycle_info) {
        instance->lifecycle_callback.instance = instance;
        instance->lifecycle_callback.flags = lifecycle_info->flags;
        instance->lifecycle_callback.callback = lifecycle_info->pfnCallback;
        instance->lifecycle_callback.user_data = lifecycle_info->pUserData;
        instance->lifecycle_callback.lifecycle = true;
    }
    auto **callback_link = &instance->instance_debug_utils_callbacks;
    for (auto *chain = static_cast<const VkBaseInStructure *>(info->pNext); chain;
         chain = chain->pNext) {
        if (chain->sType != VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT)
            continue;
        auto *callback = allocate_vulkan_object<VkInstanceDebugUtilsCallback_T>(allocator,
            VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
        if (!callback) {
            while (instance->instance_debug_utils_callbacks) {
                auto *next = instance->instance_debug_utils_callbacks->next;
                free_vulkan_object(instance->instance_debug_utils_callbacks, instance->allocator);
                instance->instance_debug_utils_callbacks = next;
            }
            const VkAllocationCallbacks instance_allocator = instance->allocator;
            instance->~VkInstance_T();
            if (instance_allocator.pfnFree)
                instance_allocator.pfnFree(instance_allocator.pUserData, instance);
            else
                std::free(instance);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        callback->create_info = *reinterpret_cast<
            const VkDebugUtilsMessengerCreateInfoEXT *>(chain);
        callback->create_info.pNext = nullptr;
        *callback_link = callback;
        callback_link = &callback->next;
    }
#ifdef _WIN32
    // An unavailable DXGI factory leaves the instance with no WDDM candidates.
    CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void **>(&instance->factory));
    if (instance->factory) instance->factory_generation = 1;
#ifdef OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY
    instance->discovery_backend = {instance, production_adapter_at, production_probe, production_identity};
    instance->has_discovery_backend = true;
#endif
#endif
    if (instance->instance_debug_utils_callbacks)
        dispatch_instance_debug_utils_lifecycle(instance,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
            "OSVGPU-INSTANCE-CREATED", 1, "Vulkan instance created");
    if (lifecycle_info && (lifecycle_info->flags & VK_DEBUG_REPORT_INFORMATION_BIT_EXT))
        invoke_debug_report_callback(instance->lifecycle_callback.callback,
            VK_DEBUG_REPORT_INFORMATION_BIT_EXT,
            VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT, uint64_t{0},
            0, 0, "OSVGPU", "instance created", instance->lifecycle_callback.user_data);
    *out = instance;
    return VK_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
// For tests/test_vulkan_core_lifetime.cpp: hold the command registry lock to
// show which commands wait for it, and read a command buffer's state.
extern "C" void osvgpu_vulkan_fixture_hold_command_registry(VkDevice device, bool hold)
{
    if (hold) AcquireSRWLockExclusive(&device->command_pool_lock);
    else ReleaseSRWLockExclusive(&device->command_pool_lock);
}
extern "C" uint32_t osvgpu_vulkan_fixture_command_state(VkCommandBuffer buffer)
{
    return static_cast<uint32_t>(buffer->state.load());
}
#endif

static VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance instance, const VkAllocationCallbacks *)
{
    if (!instance)
        return;
    if (instance->instance_debug_utils_callbacks)
        dispatch_instance_debug_utils_lifecycle(instance,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
            "OSVGPU-INSTANCE-DESTROYED", 2, "Vulkan instance is being destroyed");
    if (instance->lifecycle_callback.callback &&
        (instance->lifecycle_callback.flags & VK_DEBUG_REPORT_INFORMATION_BIT_EXT))
        invoke_debug_report_callback(instance->lifecycle_callback.callback,
            VK_DEBUG_REPORT_INFORMATION_BIT_EXT,
            VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT, uint64_t{0},
            0, 0, "OSVGPU", "instance destroyed", instance->lifecycle_callback.user_data);
    while (instance->debug_utils_messengers) {
        auto *messenger = instance->debug_utils_messengers;
        instance->debug_utils_messengers = messenger->next;
        const VkAllocationCallbacks messenger_allocator = messenger->allocator;
        free_vulkan_object(messenger, messenger_allocator);
    }
    while (instance->instance_debug_utils_callbacks) {
        auto *callback = instance->instance_debug_utils_callbacks;
        instance->instance_debug_utils_callbacks = callback->next;
        free_vulkan_object(callback, instance->allocator);
    }
    {
        std::unique_lock<osvgpu_recursive_mutex> guard(instance->debug_report_mutex);
        auto *callback = instance->debug_report_callbacks;
        instance->debug_report_callbacks = nullptr;
        while (callback) {
            auto *next = callback->next;
            while (callback->active)
                instance->debug_report_changed.wait(guard);
            const VkAllocationCallbacks stored = callback->allocator;
            callback->~VkDebugReportCallbackEXT_T();
            if (stored.pfnFree) stored.pfnFree(stored.pUserData, callback);
            else std::free(callback);
            callback = next;
        }
    }
#ifdef _WIN32
    AcquireSRWLockExclusive(&instance->discovery_lock);
    instance->has_discovery_backend.store(false, std::memory_order_release);
    for (uint32_t i = 0; i < instance->physical_count; ++i)
        free_vulkan_object(instance->physical_devices[i], instance->allocator);
    if (instance->physical_devices) {
        if (instance->allocator.pfnFree)
            instance->allocator.pfnFree(instance->allocator.pUserData, instance->physical_devices);
        else
            std::free(instance->physical_devices);
    }
    ReleaseSRWLockExclusive(&instance->discovery_lock);
    if (instance->factory)
        instance->factory->Release();
#endif
    const VkAllocationCallbacks allocator = instance->allocator;
    instance->~VkInstance_T();
    if (allocator.pfnFree)
        allocator.pfnFree(allocator.pUserData, instance);
    else
        std::free(instance);
}

[[maybe_unused]] static VKAPI_ATTR VkResult VKAPI_CALL create_debug_report_callback(
    VkInstance instance, const VkDebugReportCallbackCreateInfoEXT *info,
    const VkAllocationCallbacks *allocator, VkDebugReportCallbackEXT *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!instance || !instance->debug_report_enabled) return VK_ERROR_EXTENSION_NOT_PRESENT;
    constexpr VkDebugReportFlagsEXT valid = VK_DEBUG_REPORT_INFORMATION_BIT_EXT |
        VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT |
        VK_DEBUG_REPORT_ERROR_BIT_EXT | VK_DEBUG_REPORT_DEBUG_BIT_EXT;
    if (!info || info->sType != VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT ||
        info->pNext || !info->pfnCallback || (info->flags & ~valid))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (allocator && (!allocator->pfnAllocation || !allocator->pfnReallocation || !allocator->pfnFree))
        return VK_ERROR_INITIALIZATION_FAILED;
    void *storage = allocator
        ? allocator->pfnAllocation(allocator->pUserData, sizeof(VkDebugReportCallbackEXT_T),
              alignof(VkDebugReportCallbackEXT_T), VK_SYSTEM_ALLOCATION_SCOPE_OBJECT)
        : std::malloc(sizeof(VkDebugReportCallbackEXT_T));
    if (!storage) return VK_ERROR_OUT_OF_HOST_MEMORY;
    auto *callback = new (storage) VkDebugReportCallbackEXT_T{};
    callback->instance = instance;
    if (allocator) callback->allocator = *allocator;
    callback->flags = info->flags;
    callback->callback = info->pfnCallback;
    callback->user_data = info->pUserData;
    {
        std::lock_guard<osvgpu_recursive_mutex> guard(instance->debug_report_mutex);
        callback->id = ++instance->next_debug_report_id;
        callback->next = instance->debug_report_callbacks;
        instance->debug_report_callbacks = callback;
    }
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE)
    debug_report_fixture_callback_creations.fetch_add(1);
#endif
    *out = callback;
    return VK_SUCCESS;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL destroy_debug_report_callback(
    VkInstance instance, VkDebugReportCallbackEXT handle, const VkAllocationCallbacks *)
{
    if (!instance || !handle || !instance->debug_report_enabled) return;
    auto *callback = reinterpret_cast<VkDebugReportCallbackEXT_T *>(handle);
    {
        std::unique_lock<osvgpu_recursive_mutex> guard(instance->debug_report_mutex);
        auto **link = &instance->debug_report_callbacks;
        while (*link && *link != callback) link = &(*link)->next;
        if (!*link || callback->instance != instance || callback->lifecycle) return;
        *link = callback->next;
        while (callback->active)
            instance->debug_report_changed.wait(guard);
    }
    const VkAllocationCallbacks stored = callback->allocator;
    callback->~VkDebugReportCallbackEXT_T();
    if (stored.pfnFree) stored.pfnFree(stored.pUserData, callback);
    else std::free(callback);
}

[[maybe_unused]] static void dispatch_debug_report_message(
    VkInstance instance, VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT object_type,
    uint64_t object, size_t location, int32_t message_code, const char *layer_prefix,
    const char *message)
{
    if (!instance || !instance->debug_report_enabled || !flags) return;
    uint64_t last_id = 0;
    uint64_t last_visible_id;
    {
        std::lock_guard<osvgpu_recursive_mutex> guard(instance->debug_report_mutex);
        last_visible_id = instance->next_debug_report_id;
    }
    for (;;) {
        VkDebugReportCallbackEXT_T *selected = nullptr;
        PFN_vkDebugReportCallbackEXT callback_fn = nullptr;
        void *user_data = nullptr;
        uint64_t selected_id = 0;
        {
            std::lock_guard<osvgpu_recursive_mutex> guard(instance->debug_report_mutex);
            for (auto *callback = instance->debug_report_callbacks; callback;
                 callback = callback->next) {
                if (callback->id > last_id && callback->id <= last_visible_id &&
                    (callback->flags & flags) &&
                    (!selected || callback->id < selected->id))
                    selected = callback;
            }
            if (!selected)
                break;
            ++selected->active;
            selected_id = selected->id;
            callback_fn = selected->callback;
            user_data = selected->user_data;
        }
        invoke_debug_report_callback(callback_fn, flags, object_type, object, location,
            message_code, layer_prefix, message, user_data);
        {
            std::lock_guard<osvgpu_recursive_mutex> guard(instance->debug_report_mutex);
            --selected->active;
            instance->debug_report_changed.notify_all();
        }
        last_id = selected_id;
    }
}

static void invoke_debug_report_callback(PFN_vkDebugReportCallbackEXT callback_fn,
    VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT object_type, uint64_t object,
    size_t location, int32_t message_code, const char *layer_prefix,
    const char *message, void *user_data)
{
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE)
    debug_report_fixture_callback_invocations.fetch_add(1);
#endif
    callback_fn(flags, object_type, object, location, message_code,
                layer_prefix, message, user_data);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL debug_report_message(
    VkInstance instance, VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT object_type,
    uint64_t object, size_t location, int32_t message_code, const char *layer_prefix,
    const char *message)
{
    if (!instance)
        return;
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE)
    if (instance->debug_report_enabled)
        debug_report_fixture_message_entries.fetch_add(1);
#endif
    // Khronos' loader registers the application's callback locally and with
    // each ICD, then forwards vkDebugReportMessageEXT to ICDs and invokes its
    // local registry. This ICD ABI carries no routing discriminator, so a
    // forwarded submit can reach both registrations. Keep driver dispatch
    // intact; do not guess the origin or suppress driver-origin reports.
    dispatch_debug_report_message(instance, flags, object_type, object, location,
                                  message_code, layer_prefix, message);
}

#if defined(OSVGPU_DEBUG_REPORT_FIXTURE) || (defined(_WIN32) && defined(OSVGPU_WDDM_FIXTURE))
extern "C" ICD_EXPORT void osvgpu_vulkan_fixture_debug_report(
    VkInstance instance, VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT object_type,
    uint64_t object, size_t location, int32_t message_code, const char *layer_prefix,
    const char *message)
{
    dispatch_debug_report_message(instance, flags, object_type, object, location,
                                  message_code, layer_prefix, message);
}
#endif


#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
static VkResult discover_instance_adapters(VkInstance instance);
static VkPhysicalDevice active_physical_at(VkInstance instance, uint32_t ordinal);
#endif

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_physical_devices(
    VkInstance instance, uint32_t *count, VkPhysicalDevice *devices)
{
    if (!instance || !count)
        return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t capacity = devices ? *count : 0;
#if defined(_WIN32) && (defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY))
    discovery_lock_guard guard(instance->discovery_lock);
    *count = 0;
    const VkResult discovery = discover_instance_adapters(instance);
    if (discovery != VK_SUCCESS) return discovery;
    const uint32_t available = instance->active_physical_count;
#else
    const uint32_t available = 0;
#endif
    if (!devices) {
        *count = available;
        return VK_SUCCESS;
    }
    const uint32_t written = capacity < available ? capacity : available;
#if defined(_WIN32) && (defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY))
    for (uint32_t i = 0; i < written; ++i)
        devices[i] = active_physical_at(instance, i);
#endif
    *count = written;
    return written < available ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_physical_device_groups(
    VkInstance instance, uint32_t *count, VkPhysicalDeviceGroupProperties *groups)
{
    if (!instance || !count)
        return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t capacity = groups ? *count : 0;
#if defined(_WIN32) && (defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY))
    discovery_lock_guard guard(instance->discovery_lock);
    *count = 0;
    const VkResult discovery = discover_instance_adapters(instance);
    if (discovery != VK_SUCCESS) return discovery;
    const uint32_t available = instance->active_physical_count;
#else
    const uint32_t available = 0;
#endif
    if (!groups) {
        *count = available;
        return VK_SUCCESS;
    }
    const uint32_t written = capacity < available ? capacity : available;
#if defined(_WIN32) && (defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY))
    if (written) {
        for (uint32_t i = 0; i < written; ++i) {
            groups[i].physicalDeviceCount = 1;
            groups[i].physicalDevices[0] = active_physical_at(instance, i);
            groups[i].subsetAllocation = VK_FALSE;
        }
    }
#endif
    *count = written;
    return written < available ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_tool_properties(
    VkPhysicalDevice physical, uint32_t *count, VkPhysicalDeviceToolProperties *properties)
{
    if (!physical || !physical->instance || !physical->instance->properties2_enabled ||
        !physical->instance->tooling_info_available.load(std::memory_order_acquire) || !count)
        return VK_ERROR_INITIALIZATION_FAILED;
    // No tools are injected by this ICD. For a valid device the list is empty.
    *count = 0;
    (void)properties;
    return VK_SUCCESS;
}

#ifdef _WIN32
// Match the same adapter identity as the WGL ICD, including the exact LUID
// supplied by the loader. Only a future execution-capable backend may publish
// a physical device for a candidate.
#ifndef OSVGPU_WDDM_FIXTURE
static IDXGIAdapter1 *find_wddm_candidate(IDXGIFactory1 *factory, LUID luid)
{
    if (!factory)
        return nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && osvgpu_wddm_candidate(desc, luid))
            return adapter;
        adapter->Release();
    }
    return nullptr;
}
#endif

#ifdef OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY
static bool refresh_production_factory(VkInstance instance)
{
    if (instance->factory && instance->factory->IsCurrent()) return true;
    if (instance->factory) {
        instance->factory->Release();
        instance->factory = nullptr;
    }
    if (FAILED(CreateDXGIFactory1(IID_IDXGIFactory1,
            reinterpret_cast<void **>(&instance->factory))) || !instance->factory)
        return false;
    if (++instance->factory_generation == 0) ++instance->factory_generation;
    return true;
}

static bool production_adapter_at(void *context, uint32_t index, LUID *luid,
    bool *candidate, bool *failed)
{
    if (!context || !luid || !candidate || !failed) return false;
    *failed = false;
    auto *instance = static_cast<VkInstance>(context);
    if (!refresh_production_factory(instance)) { *failed = true; return false; }
    if (!index)
        instance->factory_scan_generation = instance->factory_generation;
    else if (instance->factory_scan_generation != instance->factory_generation) {
        *failed = true;
        return false;
    }
    IDXGIAdapter1 *adapter = nullptr;
    const HRESULT enumeration = instance->factory->EnumAdapters1(index, &adapter);
    if (enumeration == DXGI_ERROR_NOT_FOUND) return false;
    if (enumeration != S_OK) {
        *failed = true;
        return false;
    }
    if (!adapter) { *failed = true; return false; }
    DXGI_ADAPTER_DESC1 desc{};
    const HRESULT status = adapter->GetDesc1(&desc);
    adapter->Release();
    if (FAILED(status)) {
        *luid = {};
        *candidate = false;
        return true;
    }
    *luid = desc.AdapterLuid;
    *candidate = osvgpu_wddm_candidate(desc, *luid);
    {
        discovery_lock_guard guard(exact_luid_lock);
        if (exact_luid_configured && (luid->LowPart != exact_luid.LowPart ||
                luid->HighPart != exact_luid.HighPart)) *candidate = false;
    }
    return true;
}

#include "vulkan/adapter_identity.inc"

static bool production_identity(void *, LUID luid, unsigned char *device_uuid,
    unsigned char *driver_uuid)
{
    // This UUID identifies the ICD implementation independently of its adapter.
    static constexpr uint8_t implementation[VK_UUID_SIZE] = {
        0xcb, 0xd8, 0x86, 0x50, 0x23, 0xf2, 0x48, 0x7c,
        0xa3, 0x54, 0x25, 0x7c, 0xcb, 0x70, 0x71, 0x5d,
    };
    if (!query_adapter_uuid(transfer_calls(), luid, device_uuid)) return false;
    std::memcpy(driver_uuid, implementation, sizeof(implementation));
    return true;
}

static NTSTATUS production_probe(void *context, LUID luid)
{
    if (!context) return STATUS_INVALID_PARAMETER;
    auto *instance = static_cast<VkInstance>(context);
    if (!refresh_production_factory(instance)) return STATUS_NOT_SUPPORTED;
    // The private probe rechecks the same real DXGI adapter identity before it
    // opens KMT, then verifies WDDM queue copy execution and CPU readback.
    return osvgpu_vulkan_probe_wddm(instance, luid);
}
#endif

// Keep pending cleanup independent of the Vulkan instance used to start it.
static SRWLOCK wddm_probe_lock = SRWLOCK_INIT;
static osvgpu_wddm_probe_state wddm_probe_state{};

#ifdef OSVGPU_WDDM_FIXTURE
extern bool fixture_wddm_candidate(LUID);
extern const osvgpu_wddm_calls fixture_wddm_calls;
#endif

#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
static VkPhysicalDevice active_physical_at(VkInstance instance, uint32_t ordinal)
{
    for (uint32_t i = 0; i < instance->physical_count; ++i) {
        auto *physical = instance->physical_devices[i];
        if (physical->seen_generation != instance->adapter_generation) continue;
        if (!ordinal--) return physical;
    }
    return VK_NULL_HANDLE;
}

struct adapter_scan_transaction {
    VkPhysicalDevice_T **original_devices;
    uint32_t original_capacity;
    uint32_t original_count;
};

static void free_physical_device_array(VkInstance instance,
    VkPhysicalDevice_T **devices)
{
    if (!devices) return;
    if (instance->allocator.pfnFree)
        instance->allocator.pfnFree(instance->allocator.pUserData, devices);
    else
        std::free(devices);
}

#include "vulkan/pci_bus_info.inc"

static VkResult add_discovered_luid(VkInstance instance, LUID luid,
    uint64_t generation, uint64_t previous_generation,
    const adapter_scan_transaction &transaction)
{
    VkPhysicalDevice_T *known = nullptr;
    for (uint32_t i = 0; i < instance->physical_count; ++i) {
        auto *physical = instance->physical_devices[i];
        if (physical->luid.LowPart == luid.LowPart &&
            physical->luid.HighPart == luid.HighPart) {
            known = physical;
            break;
        }
    }
    if (known && known->pending_generation == generation) return VK_SUCCESS;
    if (known && previous_generation &&
        known->seen_generation == previous_generation) {
        known->pending_generation = generation;
        return VK_SUCCESS;
    }
    if (!instance->has_discovery_backend.load(std::memory_order_acquire) ||
        !instance->discovery_backend.probe ||
        instance->discovery_backend.probe(instance->discovery_backend.context, luid) != STATUS_SUCCESS)
        return VK_NOT_READY;
    if (known) {
        known->pending_generation = generation;
        return VK_SUCCESS;
    }

    if (instance->physical_count == instance->physical_capacity) {
        if (instance->physical_capacity > std::numeric_limits<uint32_t>::max() / 2)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        const uint32_t next_capacity = instance->physical_capacity
            ? instance->physical_capacity * 2 : 4;
        if (next_capacity > std::numeric_limits<size_t>::max() / sizeof(*instance->physical_devices))
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        const size_t bytes = static_cast<size_t>(next_capacity) * sizeof(*instance->physical_devices);
        auto **next = static_cast<VkPhysicalDevice_T **>(instance->allocator.pfnAllocation
            ? instance->allocator.pfnAllocation(instance->allocator.pUserData, bytes,
                alignof(VkPhysicalDevice_T *), VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE)
            : std::malloc(bytes));
        if (!next) return VK_ERROR_OUT_OF_HOST_MEMORY;
        if (instance->physical_count)
            std::memcpy(next, instance->physical_devices,
                static_cast<size_t>(instance->physical_count) * sizeof(*next));
        if (instance->physical_devices != transaction.original_devices)
            free_physical_device_array(instance, instance->physical_devices);
        instance->physical_devices = next;
        instance->physical_capacity = next_capacity;
    }

    const VkAllocationCallbacks *const allocator = instance->allocator.pfnAllocation
        ? &instance->allocator : nullptr;
    auto *physical = allocate_vulkan_object<VkPhysicalDevice_T>(
        allocator, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
    if (!physical) return VK_ERROR_OUT_OF_HOST_MEMORY;
    set_loader_magic_value(physical);
    physical->instance = instance;
    physical->luid = luid;
#ifndef OSVGPU_WDDM_FIXTURE
    physical->has_pci_address = physical_pci_address(luid, physical->pci_address, physical->pci_domain);
#endif
    if (instance->discovery_backend.identity) {
        unsigned char device_uuid[VK_UUID_SIZE]{};
        unsigned char driver_uuid[VK_UUID_SIZE]{};
        if (instance->discovery_backend.identity(instance->discovery_backend.context, luid,
                device_uuid, driver_uuid)) {
            unsigned char device_or = 0;
            unsigned char driver_or = 0;
            for (uint32_t i = 0; i < VK_UUID_SIZE; ++i) {
                device_or |= device_uuid[i];
                driver_or |= driver_uuid[i];
            }
            if (device_or && driver_or) {
                std::memcpy(physical->device_uuid, device_uuid, VK_UUID_SIZE);
                std::memcpy(physical->driver_uuid, driver_uuid, VK_UUID_SIZE);
                physical->stable_identity_valid = true;
            }
        }
    }
    physical->pending_generation = generation;
    instance->physical_devices[instance->physical_count++] = physical;
    return VK_SUCCESS;
}

static void rollback_adapter_scan(VkInstance instance,
    const adapter_scan_transaction &transaction, uint64_t generation)
{
    for (uint32_t i = 0; i < transaction.original_count; ++i) {
        auto *physical = instance->physical_devices[i];
        if (physical->pending_generation == generation)
            physical->pending_generation = 0;
    }
    for (uint32_t i = transaction.original_count; i < instance->physical_count; ++i)
        free_vulkan_object(instance->physical_devices[i], instance->allocator);
    instance->physical_count = transaction.original_count;
    if (instance->physical_devices != transaction.original_devices) {
        free_physical_device_array(instance, instance->physical_devices);
        instance->physical_devices = transaction.original_devices;
        instance->physical_capacity = transaction.original_capacity;
    }
}

static VkResult discover_instance_adapters(VkInstance instance)
{
    const uint64_t previous_generation = instance->adapter_generation;
    if (previous_generation == std::numeric_limits<uint64_t>::max())
        return VK_ERROR_INITIALIZATION_FAILED;
    const uint64_t generation = previous_generation + 1;
    const adapter_scan_transaction transaction{
        instance->physical_devices, instance->physical_capacity, instance->physical_count};
    if (!instance->has_discovery_backend.load(std::memory_order_acquire) ||
        !instance->discovery_backend.adapter_at) {
        instance->adapter_generation = generation;
        instance->active_physical_count = 0;
        return VK_SUCCESS;
    }
    for (uint32_t index = 0;; ++index) {
        LUID luid{};
        bool candidate = false;
        bool failed = false;
        if (!instance->discovery_backend.adapter_at(instance->discovery_backend.context,
                index, &luid, &candidate, &failed)) {
            if (failed) {
                rollback_adapter_scan(instance, transaction, generation);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            break;
        }
        if (candidate) {
            const VkResult result = add_discovered_luid(
                instance, luid, generation, previous_generation, transaction);
            if (result == VK_ERROR_OUT_OF_HOST_MEMORY) {
                rollback_adapter_scan(instance, transaction, generation);
                return result;
            }
        }
        if (index == std::numeric_limits<uint32_t>::max()) break;
    }
#ifdef OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY
    // IsCurrent becomes false when DXGI's adapter topology changes. Do not
    // publish a mixed scan; the next enumeration recreates and rescans.
    if (instance->factory && !instance->factory->IsCurrent())
    {
        rollback_adapter_scan(instance, transaction, generation);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
#endif
    bool any_published = false;
    for (uint32_t i = 0; i < instance->physical_count; ++i) {
        auto *physical = instance->physical_devices[i];
        if (physical->pending_generation == generation) {
            physical->seen_generation = generation;
            physical->pending_generation = 0;
            physical->published.store(true, std::memory_order_release);
        }
        if (physical->published.load(std::memory_order_acquire))
            any_published = true;
    }
    instance->adapter_generation = generation;
    instance->active_physical_count = 0;
    for (uint32_t i = 0; i < instance->physical_count; ++i)
        if (instance->physical_devices[i]->seen_generation == generation)
            ++instance->active_physical_count;
    if (any_published)
        instance->tooling_info_available.store(true, std::memory_order_release);
    if (instance->physical_devices != transaction.original_devices)
        free_physical_device_array(instance, transaction.original_devices);
    return VK_SUCCESS;
}
#endif

// Private qualification entry. It is deliberately outside Vulkan dispatch.
extern "C" ICD_EXPORT NTSTATUS WINAPI osvgpu_vulkan_probe_wddm(VkInstance instance, LUID luid)
{
    if (!instance)
        return STATUS_INVALID_PARAMETER;
#ifdef OSVGPU_WDDM_FIXTURE
    const auto &calls = fixture_wddm_calls;
#else
    const osvgpu_wddm_calls calls{
        D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo, D3DKMTCreateDevice,
        D3DKMTCreateContext, osvgpu_kmt_create_allocation, osvgpu_kmt_destroy_allocation,
        D3DKMTDestroyContext, osvgpu_kmt_destroy_device, D3DKMTCloseAdapter,
        D3DKMTRender, D3DKMTSignalSynchronizationObjectFromGpu2, D3DKMTLock, D3DKMTUnlock, D3DKMTEscape
    };
#endif
    AcquireSRWLockExclusive(&wddm_probe_lock);
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (wddm_probe_state.pending()) {
        status = osvgpu_cleanup_wddm_probe(wddm_probe_state, calls);
        if (status == STATUS_SUCCESS)
            status = STATUS_RETRY;
    } else {
#ifdef OSVGPU_WDDM_FIXTURE
        if (fixture_wddm_candidate(luid))
            status = osvgpu_probe_wddm_queue(luid, wddm_probe_state, calls);
#else
        if (auto *candidate = find_wddm_candidate(instance->factory, luid)) {
            // A failed teardown can outlive all instances and caller DLL references.
            HMODULE module{};
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_PIN,
                                  reinterpret_cast<LPCWSTR>(&wddm_probe_state), &module))
                status = osvgpu_probe_wddm_queue(luid, wddm_probe_state, calls);
            else
                status = STATUS_UNSUCCESSFUL;
            candidate->Release();
        }
#endif
    }
    ReleaseSRWLockExclusive(&wddm_probe_lock);
    return status;
}

extern "C" ICD_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vk_icdEnumerateAdapterPhysicalDevices(VkInstance instance, LUID luid,
                                     uint32_t *count, VkPhysicalDevice *devices)
{
    if (!instance || !count) return VK_ERROR_INITIALIZATION_FAILED;
    discovery_lock_guard guard(instance->discovery_lock);
    const uint32_t capacity = devices ? *count : 0;
    *count = 0;
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    const VkResult discovery = discover_instance_adapters(instance);
    if (discovery != VK_SUCCESS) return discovery;
    for (uint32_t i = 0; i < instance->physical_count; ++i) {
        const auto *known = instance->physical_devices[i];
        if (known->seen_generation != instance->adapter_generation ||
            known->luid.LowPart != luid.LowPart || known->luid.HighPart != luid.HighPart)
            continue;
        if (!devices) { *count = 1; return VK_SUCCESS; }
        if (!capacity) return VK_INCOMPLETE;
        devices[0] = instance->physical_devices[i];
        *count = 1;
        return VK_SUCCESS;
    }
    return VK_SUCCESS;
#else
    (void)capacity;
    (void)devices;
    if (auto *candidate = find_wddm_candidate(instance->factory, luid))
        candidate->Release();
    return enumerate_physical_devices(instance, count, devices);
#endif
}
#endif

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance instance, const osvgpu_vulkan_discovery_backend *backend)
{
    if (!instance) return;
    AcquireSRWLockExclusive(&instance->discovery_lock);
    if (backend) {
        instance->discovery_backend = *backend;
        instance->has_discovery_backend.store(true, std::memory_order_release);
    } else {
        instance->has_discovery_backend.store(false, std::memory_order_release);
        instance->discovery_backend = {};
    }
    ReleaseSRWLockExclusive(&instance->discovery_lock);
}
#endif

// Loaders resolve these core commands when creating an instance. An application
// cannot reach them with a valid handle until enumeration publishes a device.
static void osvgpu_draw_features(VkPhysicalDevice, VkPhysicalDeviceFeatures *);
static bool osvgpu_draw_capable(VkPhysicalDevice);

static void output_get_core_features(VkPhysicalDevice, VkPhysicalDeviceFeatures &);
#ifdef _WIN32
static bool physical_instancing_enabled(VkPhysicalDevice physical);
#endif

static VKAPI_ATTR void VKAPI_CALL get_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures *out)
{
    *out = {};
    osvgpu_draw_features(physical, out);
#ifdef _WIN32
    output_get_core_features(physical, *out);
    out->drawIndirectFirstInstance = physical_instancing_enabled(physical);
#endif
}

// Bounds on render pass and framebuffer objects (vulkan/render_pass.inc).
static constexpr uint32_t osvgpu_max_color_attachments = 8;
static constexpr uint32_t transfer_image_3d_limit = 256;
static constexpr uint32_t transfer_image_cube_limit = 1672;
static constexpr uint32_t full_cube_dimension = 4096;
static_assert(uint64_t{full_cube_dimension} * full_cube_dimension * 6 * 4 == OSVGPU_FULL_CUBE_MAX_BYTES);
static constexpr uint32_t transfer_image_cube_faces = 6;
static_assert(uint64_t{transfer_image_3d_limit} * transfer_image_3d_limit *
    transfer_image_3d_limit * 4 <= OSVGPU_LARGE_IMAGE_MAX_BYTES);
static_assert(uint64_t{transfer_image_cube_limit} * transfer_image_cube_limit *
    transfer_image_cube_faces * 4 <= OSVGPU_LARGE_IMAGE_MAX_BYTES);

static constexpr uint32_t osvgpu_max_framebuffer_dimension = 4096;
static constexpr uint32_t osvgpu_max_framebuffer_layers = 256;

static bool physical_graphics_enabled(VkPhysicalDevice physical, bool indexed = false, bool extended = false, bool attachment_work = false, bool uniform = false, bool raster = false, bool output = false);
static bool physical_raster_enabled(VkPhysicalDevice physical); // vulkan/raster_state.inc
static bool raster_extension_available(VkPhysicalDevice physical);
#include "vulkan/device_extension_dependencies.inc"
// vulkan/fragment_restriction.inc
static uint32_t physical_restriction_extension_count(VkPhysicalDevice physical);
static void write_restriction_extension(uint32_t index, VkExtensionProperties &out);
static void invalidate_restriction_dynamic_state(osvgpu_dynamic_state &state,
    const osvgpu_pipeline_fragment_state &pipeline);
static constexpr VkExtent3D graphics_max_extent(bool extended)
{
    return extended ? VkExtent3D{OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION,
        OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION, 1} :
        VkExtent3D{OSVGPU_SPIRV_LEGACY_WIDTH, OSVGPU_SPIRV_LEGACY_HEIGHT, 1};
}
// The extent of linear RGBA8 colour targets, and with them of framebuffers and
// viewports. Other attachments keep graphics_max_extent.
static constexpr VkExtent3D graphics_color_extent(bool extended, bool large)
{
    return extended && large ? VkExtent3D{OSVGPU_LARGE_RENDER_MAX_DIMENSION,
        OSVGPU_LARGE_RENDER_MAX_DIMENSION, 1} : graphics_max_extent(extended);
}
static_assert(OSVGPU_LARGE_RENDER_MAX_DIMENSION == osvgpu_max_framebuffer_dimension, "");
static bool physical_large_render(VkPhysicalDevice physical);
static bool physical_copy_commands2_supported(VkPhysicalDevice physical); // vulkan/transfer2.inc
static bool physical_push_descriptor_supported(VkPhysicalDevice physical); // vulkan/push_descriptors.inc
static bool physical_transfer_capabilities(VkPhysicalDevice physical, uint32_t bits,
    uint32_t features3 = 0);
static bool physical_storage_images(VkPhysicalDevice physical);
// vulkan/spirv_sampled.inc
static bool physical_sampled_supported(VkPhysicalDevice physical);
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
static bool physical_win32_texture(VkPhysicalDevice physical)
{
    return physical && physical->instance && physical->stable_identity_valid &&
        physical->instance->external_memory_capabilities_enabled && physical_sampled_supported(physical);
}
static bool physical_win32_fence(VkPhysicalDevice physical)
{
    return physical && physical->instance && physical->stable_identity_valid &&
        physical->instance->external_semaphore_capabilities_enabled;
}

static constexpr VkImageUsageFlags win32_texture_usage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

static bool win32_texture_shape(VkFormat format, VkImageType type, VkImageTiling tiling,
    VkImageUsageFlags usage, VkImageCreateFlags flags)
{
    return format == VK_FORMAT_R8G8B8A8_UNORM && type == VK_IMAGE_TYPE_2D &&
        tiling == VK_IMAGE_TILING_LINEAR && !flags && usage && !(usage & ~win32_texture_usage);
}
#endif
static bool physical_spatial_sampled_supported(VkPhysicalDevice physical);
static bool sampled_enabled(VkDevice device);
static VkImageView find_live_image_view(VkDevice device, VkImageView view); // vulkan/render_pass.inc
static VkBufferView find_live_buffer_view(VkDevice device, VkBufferView view);
static bool sampled_descriptor_type(VkDescriptorType type);
static bool physical_storage_image_atomics(VkPhysicalDevice physical);
static bool physical_copy_pitch128(VkPhysicalDevice physical); // vulkan/transfer2.inc
// vulkan/host_image_copy.inc
static bool physical_host_image_copy_supported(VkPhysicalDevice physical);
static void host_copy_properties(VkPhysicalDeviceHostImageCopyProperties *out);

static VkQueueFlags physical_shader_queue_flags(VkPhysicalDevice physical,
    bool indexed = false, bool extended = false, bool attachment_work = false, bool uniform = false,
    bool raster = false, bool output = false, bool depth = false, bool d16_readback = false,
    bool *grid = nullptr, uint32_t required_features2 = 0, bool instancing = false, bool draw_parameters = false, bool *subgroup = nullptr,
    bool *large_image = nullptr, bool *d16_msaa4 = nullptr, uint32_t *features3 = nullptr,
    bool *tiles = nullptr, bool multiview = false,
    bool *spatial_sample = nullptr,
    bool *full_cube = nullptr,
    bool *optimal_mips = nullptr,
    bool *large_render = nullptr);
static bool physical_rgba8_msaa4(VkPhysicalDevice physical);
static osvgpu_umd_resource_desc rgba8_4x_attachment_desc(VkExtent2D extent);
static bool physical_d24s8_supported(VkPhysicalDevice physical);
static bool physical_depth_enabled(VkPhysicalDevice physical, bool readback = false,
    bool *msaa4 = nullptr);

// Only matched trial builds and the WDDM replay may expose the pinned profile.
#ifndef OSVGPU_VULKAN_TEST_COMPUTE
#ifdef OSVGPU_WDDM_FIXTURE
#define OSVGPU_VULKAN_TEST_COMPUTE 1
#else
#define OSVGPU_VULKAN_TEST_COMPUTE 0
#endif
#endif
static constexpr bool test_compute_queue = OSVGPU_VULKAN_TEST_COMPUTE != 0;
#ifndef OSVGPU_VULKAN_TEST_DISPATCH_BASE
#define OSVGPU_VULKAN_TEST_DISPATCH_BASE 0
#endif
// vkCmdDispatchBase on a device that reports API 1.0 (no VK_KHR_device_group) is for the WDDM
// fixture build only. Other builds expose it only when the device reports API 1.1.
#ifdef OSVGPU_WDDM_FIXTURE
static constexpr bool fixture_dispatch_base = OSVGPU_VULKAN_TEST_DISPATCH_BASE != 0;
#else
static constexpr bool fixture_dispatch_base = false;
#endif
static constexpr uint32_t pinned_compute_group_count_limit =
    OSVGPU_COMPUTE_GROUP_COUNT_LIMIT;

static bool compute_enabled(VkDevice device)
{
    return test_compute_queue && device && device->transfer &&
        device->transfer->backend.spirv_compute_store;
}

static bool compute_grid_enabled(VkDevice device)
{
    return compute_enabled(device) && device->transfer->backend.spirv_compute_grid;
}

static bool general_dispatch_base_enabled(VkDevice device)
{
    return compute_enabled(device) && device->transfer->backend.general_dispatch_base;
}

static bool compute_tiles_enabled(VkDevice device)
{
    return compute_enabled(device) && device->transfer->backend.spirv_compute_tiles;
}

#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
static uint32_t graphics_input_attachment_limit(VkPhysicalDevice physical)
{
    // The samplerless RGBA8 path has four fragment input slots.
    return physical_graphics_enabled(physical, false, true, true, true) ? OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS : 0u;
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL get_image_format_properties(
    VkPhysicalDevice physical, VkFormat format, VkImageType type, VkImageTiling tiling,
    VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *out);

static uint32_t graphics_framebuffer_layer_limit(VkPhysicalDevice physical)
{
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(_WIN32)
    if (!physical_graphics_enabled(physical, false, false, true)) return 1;
    VkImageFormatProperties image{};
    if (get_image_format_properties(physical, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            0, &image) == VK_SUCCESS) {
#ifdef OSVGPU_WDDM_FIXTURE
        return image.maxArrayLayers;
#else
        // Only enable the trial limit with the RGBA8 array backing available.
        if (image.maxArrayLayers >= osvgpu_max_framebuffer_layers)
            return osvgpu_max_framebuffer_layers;
#endif
    }
#else
    (void)physical;
#endif
    return 1;
}

static VKAPI_ATTR void VKAPI_CALL get_properties(VkPhysicalDevice physical, VkPhysicalDeviceProperties *out)
{
    *out = {};
#ifdef _WIN32
    if (physical && physical->instance &&
        owns_physical(physical)) {
        out->apiVersion = osvgpu_device_api_version;
        // 1 is required where multiDrawIndirect is not offered.
        out->limits.maxDrawIndirectCount = 1;
#ifdef OSVGPU_RECORDING_FIXTURE
        // Limits the recording test's valid calls depend on. multiViewport is
        // not offered, so there is one viewport.
        out->limits.maxViewports = 1;
        out->limits.maxViewportDimensions[0] = osvgpu_max_framebuffer_dimension;
        out->limits.maxViewportDimensions[1] = osvgpu_max_framebuffer_dimension;
        out->limits.viewportBoundsRange[0] = -2.0f * osvgpu_max_framebuffer_dimension;
        out->limits.viewportBoundsRange[1] = 2.0f * osvgpu_max_framebuffer_dimension - 1;
        out->limits.maxFramebufferWidth = osvgpu_max_framebuffer_dimension;
        out->limits.maxFramebufferHeight = osvgpu_max_framebuffer_dimension;
        out->limits.maxFramebufferLayers = osvgpu_max_framebuffer_layers;
        out->limits.maxColorAttachments = OSVGPU_MAX_SCOPE_COLORS;
        out->limits.maxBoundDescriptorSets = 4;
        out->limits.maxPushConstantsSize = 128;
        // 64 is the pipeline layout bound of this driver.
        out->limits.maxPerStageDescriptorSamplers = 64;
        out->limits.maxPerStageDescriptorUniformBuffers = 64;
        out->limits.maxPerStageDescriptorStorageBuffers = 64;
        out->limits.maxPerStageDescriptorSampledImages = 64;
        out->limits.maxPerStageDescriptorStorageImages = 64;
        out->limits.maxPerStageDescriptorInputAttachments = 64;
        out->limits.maxPerStageResources = 64;
        out->limits.maxDescriptorSetSamplers = 64;
        out->limits.maxDescriptorSetUniformBuffers = 64;
        out->limits.maxDescriptorSetUniformBuffersDynamic = 64;
        out->limits.maxDescriptorSetStorageBuffers = 64;
        out->limits.maxDescriptorSetStorageBuffersDynamic = 64;
        out->limits.maxDescriptorSetSampledImages = 64;
        out->limits.maxDescriptorSetStorageImages = 64;
        out->limits.maxDescriptorSetInputAttachments = 64;
        out->limits.minUniformBufferOffsetAlignment = 4;
        out->limits.minStorageBufferOffsetAlignment = 4;
        out->limits.maxVertexInputBindings = OSVGPU_MAX_VERTEX_BINDINGS;
        out->limits.maxVertexInputBindingStride = OSVGPU_MAX_VERTEX_STRIDE;
        out->limits.maxUniformBufferRange = 65536;
        out->limits.maxStorageBufferRange = 1u << 27;
        out->limits.framebufferColorSampleCounts = VK_SAMPLE_COUNT_1_BIT;
#endif
        out->driverVersion = 1;
        out->vendorID = 0x10de;
        out->deviceID = 0x26b1;
        std::memcpy(out->pipelineCacheUUID, osvgpu_pipeline_cache_uuid,
            sizeof(osvgpu_pipeline_cache_uuid));
        /* A mediated share of the host adapter. The name states the current
         * capability so tools do not present it as a full graphics device. */
        out->deviceType = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU;
        bool grid = false, subgroup = false;
        bool large_image = false;
        bool full_cube = false;
        const VkQueueFlags shader_queues = physical_shader_queue_flags(
            physical, false, false, false, false, false, false, false, false, &grid, 0, false, false,
            &subgroup, &large_image, nullptr, nullptr, nullptr, false, nullptr, &full_cube);
        out->limits.maxImageArrayLayers = 1;
        if (large_image) {
            out->limits.maxImageDimension3D = transfer_image_3d_limit;
            out->limits.maxImageDimensionCube = full_cube ? full_cube_dimension : transfer_image_cube_limit;
            out->limits.maxImageArrayLayers = full_cube ? OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS :
                transfer_image_cube_faces;
        }
        const bool graphics = (shader_queues & VK_QUEUE_GRAPHICS_BIT) != 0;
        const bool compute = (shader_queues & VK_QUEUE_COMPUTE_BIT) != 0;
        std::strcpy(out->deviceName, compute ? "Open Source vGPU (RTX 6000 Ada, experimental compute)" : graphics ? "Open Source vGPU (NVIDIA RTX 6000 Ada, SPIR-V graphics)" :
            "Open Source vGPU (NVIDIA RTX 6000 Ada, transfer only)");
        out->limits.maxMemoryAllocationCount = osvgpu_max_memory_allocations;
        out->limits.maxSamplerAllocationCount = osvgpu_max_sampler_allocations;
        out->limits.maxSamplerLodBias = 2.0f; /* osvgpu_max_sampler_lod_bias */
        out->limits.maxSamplerAnisotropy = 1.0f;
#ifdef OSVGPU_WDDM_FIXTURE
        out->limits.maxTexelBufferElements = osvgpu_wddm_max_buffer_bytes;
        out->limits.minTexelBufferOffsetAlignment = 4;
#endif
        out->limits.minMemoryMapAlignment = 64;
        out->limits.nonCoherentAtomSize = 1;
        // R8 transfer images can use the byte-buffer limit along one axis.
        out->limits.maxImageDimension1D = static_cast<uint32_t>(osvgpu_wddm_max_buffer_bytes);
        out->limits.maxImageDimension2D = static_cast<uint32_t>(osvgpu_wddm_max_buffer_bytes);
        if (graphics) {
            auto &limits = out->limits;
            // Large backing raised this above; layered attachments need at least these.
            limits.maxImageArrayLayers = std::max<uint32_t>(limits.maxImageArrayLayers,
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
                osvgpu_color_attachment_layers);
#else
                1u);
#endif
            limits.bufferImageGranularity = 1; // Each binding starts on a separate backing page.
            limits.minTexelBufferOffsetAlignment = 1;
            limits.minUniformBufferOffsetAlignment = 1;
            limits.minStorageBufferOffsetAlignment = 1;
            limits.maxPerStageResources = 1; // The fragment color attachment.
            if (physical_graphics_enabled(physical, true, true, true, true)) {
                limits.maxUniformBufferRange = OSVGPU_SPIRV_UNIFORM_MAX_BYTES;
                limits.minUniformBufferOffsetAlignment = OSVGPU_SPIRV_UNIFORM_ALIGNMENT;
                limits.maxBoundDescriptorSets = 1;
                limits.maxPerStageDescriptorUniformBuffers = 1;
                limits.maxDescriptorSetUniformBuffers = 2;
                limits.maxPerStageResources = 2;
                // Push constants reach the graphics stages in the same uniform
                // packet. vkCmdPushConstants and each stage's push state hold
                // 128 bytes, the Vulkan 1.0 minimum.
                limits.maxPushConstantsSize = 128;
            }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            const auto input_limit = graphics_input_attachment_limit(physical);
            limits.maxPerStageDescriptorInputAttachments = input_limit;
            limits.maxDescriptorSetInputAttachments = input_limit;
            if (input_limit) limits.maxPerStageResources = input_limit + 1;
#endif
            if (physical_sampled_supported(physical)) {
                limits.maxPerStageDescriptorSamplers = OSVGPU_SPIRV_SAMPLED_SAMPLERS;
                limits.maxPerStageDescriptorSampledImages = OSVGPU_SPIRV_SAMPLED_TEXTURES;
                limits.maxDescriptorSetSamplers = osvgpu_max_set_sampled_descriptors;
                limits.maxDescriptorSetSampledImages = osvgpu_max_set_sampled_descriptors;
                limits.sampledImageColorSampleCounts = VK_SAMPLE_COUNT_1_BIT;
                limits.subTexelPrecisionBits = 4;
                if (physical_transfer_capabilities(physical,
                        OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 |
                        OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
                        OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS |
                        OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED,
                        OSVGPU_UMD_FEATURE3_INTEGER_SAMPLED))
                    limits.sampledImageIntegerSampleCounts = VK_SAMPLE_COUNT_1_BIT;
                bool optimal_mips = false;
                physical_shader_queue_flags(physical, false, false, false, false, false, false,
                    false, false, nullptr, 0, false, false, nullptr, nullptr, nullptr, nullptr, nullptr, false, nullptr,
                    nullptr, &optimal_mips);
                if (optimal_mips && physical_transfer_capabilities(physical,
                        OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED))
                    limits.mipmapPrecisionBits = 4;
            }
            limits.maxVertexInputAttributes = 1;
            limits.maxVertexInputBindings = 1;
            limits.maxVertexInputBindingStride = 16;
            limits.maxVertexOutputComponents = 68; // Position plus 16 vec4 locations.
            limits.maxFragmentInputComponents = 64; // 16 vec4 locations.
            limits.maxFragmentOutputAttachments = 1;
            limits.maxFragmentCombinedOutputResources = 1;
            limits.subPixelPrecisionBits = 4;
            if (physical_graphics_enabled(physical, true))
                limits.maxDrawIndexedIndexValue = OSVGPU_SPIRV_MAX_INDEX;
            if (osvgpu_draw_capable(physical))
                limits.maxDrawIndirectCount = 65535; // osvgpu_max_draw_indirect_count
            const bool large_render = physical_large_render(physical);
            const auto extent = graphics_color_extent(
                physical_graphics_enabled(physical, false, true), large_render);
            limits.maxViewports = 1;
            limits.maxViewportDimensions[0] = extent.width;
            limits.maxViewportDimensions[1] = extent.height;
            limits.viewportBoundsRange[0] = large_render ? -2.0f * extent.width : 0.0f;
            limits.viewportBoundsRange[1] = large_render ? 2.0f * extent.width - 1 : extent.width;
            limits.viewportSubPixelBits = 4;
            limits.maxFramebufferWidth = extent.width;
            limits.maxFramebufferHeight = extent.height;
            limits.maxFramebufferLayers = graphics_framebuffer_layer_limit(physical);
            limits.framebufferColorSampleCounts = VK_SAMPLE_COUNT_1_BIT;
            bool msaa4 = false;
            if (physical_depth_enabled(physical, false, &msaa4))
                limits.framebufferDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT |
                    (msaa4 ? VK_SAMPLE_COUNT_4_BIT : 0);
            // 4x images cannot be sampled, so the sampled counts stay 1x.
            if (physical_rgba8_msaa4(physical))
                limits.framebufferColorSampleCounts |= VK_SAMPLE_COUNT_4_BIT;
            if (physical_d24s8_supported(physical))
                limits.framebufferStencilSampleCounts = VK_SAMPLE_COUNT_1_BIT |
                    (physical_rgba8_msaa4(physical) ? VK_SAMPLE_COUNT_4_BIT : 0);
            limits.maxColorAttachments = 1;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            if (input_limit) {
                limits.maxColorAttachments = osvgpu_graphics_color_slots;
                limits.maxFragmentOutputAttachments = osvgpu_graphics_color_slots;
                limits.maxFragmentCombinedOutputResources = osvgpu_graphics_color_slots;
            }
#endif
            limits.discreteQueuePriorities = 1;
            limits.lineWidthRange[0] = limits.lineWidthRange[1] = 1.0f;
            if (OSVGPU_INTERNAL_POINT_LIST && physical_raster_enabled(physical))
                limits.pointSizeRange[0] = limits.pointSizeRange[1] = 1.0f;
            limits.optimalBufferCopyOffsetAlignment = 4;
            limits.optimalBufferCopyRowPitchAlignment = 4;
        }
        if (compute) {
            auto &limits = out->limits;
            limits.bufferImageGranularity = 1;
            limits.minTexelBufferOffsetAlignment = 1;
            if (!limits.minUniformBufferOffsetAlignment)
                limits.minUniformBufferOffsetAlignment = 1;
            limits.minStorageBufferOffsetAlignment = 4;
            limits.optimalBufferCopyOffsetAlignment = graphics ? 4 : 1;
            limits.optimalBufferCopyRowPitchAlignment = graphics ? 4 : 1;
            limits.maxStorageBufferRange = physical_transfer_capabilities(physical, 0,
                osvgpu_large_storage_features) ? osvgpu_large_storage_buffer_bytes :
                    osvgpu_wddm_max_buffer_bytes;
            limits.maxBoundDescriptorSets = 1;
            // Two to four storage buffers in one compute set go through command 47
            // (OSVGPU_INTERNAL_VULKAN_COMPUTE_STORAGE with isolated general compute, features3 bit 3).
            const bool storage_bank = OSVGPU_INTERNAL_VULKAN_COMPUTE_STORAGE && test_compute_queue &&
                physical_transfer_capabilities(physical, OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE,
                    OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE);
            limits.maxPerStageDescriptorStorageBuffers = storage_bank ? 4 : 1;
            limits.maxDescriptorSetStorageBuffers = storage_bank ? 4 : 1;
            if (storage_bank) limits.maxPerStageResources = std::max(limits.maxPerStageResources, 4u);
            if (physical_storage_images(physical) || physical_storage_image_atomics(physical)) {
                limits.maxPerStageDescriptorStorageImages = OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS;
                limits.maxDescriptorSetStorageImages = OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS;
                limits.maxPerStageResources = std::max(limits.maxPerStageResources,
                    OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS);
            }
            if (!limits.maxPerStageResources) limits.maxPerStageResources = 1;
            limits.discreteQueuePriorities = 1;
            const uint32_t max_local_x = subgroup ? OSVGPU_COMPUTE_SUBGROUP_BASIC_LOCAL_X :
                grid ? OSVGPU_COMPUTE_GRID_LOCAL_X : 1;
            limits.maxComputeWorkGroupInvocations = max_local_x;
            for (unsigned axis = 0; axis < 3; ++axis) {
                limits.maxComputeWorkGroupCount[axis] = grid ? OSVGPU_COMPUTE_MAX_GROUP_COUNT : compute ? pinned_compute_group_count_limit : 1;
                limits.maxComputeWorkGroupSize[axis] = axis == 0 ? max_local_x : 1;
            }
        }
        if (physical_timestamps_enabled(physical)) {
            out->limits.timestampPeriod = 1.0f; // the GPU timer counts nanoseconds
            out->limits.timestampComputeAndGraphics = VK_TRUE;
        }
        // Uniform texel buffers are read on the sampled path.
        if (graphics && out->limits.maxPerStageDescriptorSampledImages) {
            out->limits.maxTexelBufferElements = OSVGPU_SPIRV_TEXEL_BUFFER_MAX_ELEMENTS;
            out->limits.minTexelBufferOffsetAlignment = OSVGPU_SPIRV_TEXEL_BUFFER_ALIGNMENT;
        }
        // With sampled images, every per-stage descriptor limit together with
        // the fragment stage's color attachment.
        if (graphics && out->limits.maxPerStageDescriptorSampledImages)
            out->limits.maxPerStageResources =
                out->limits.maxPerStageDescriptorUniformBuffers +
                out->limits.maxPerStageDescriptorStorageBuffers +
                out->limits.maxPerStageDescriptorSampledImages +
                out->limits.maxColorAttachments;
        if (compute && (physical_storage_images(physical) || physical_storage_image_atomics(physical)))
            out->limits.storageImageSampleCounts = VK_SAMPLE_COUNT_1_BIT;
        if (graphics || compute) return;
        // Object-model limits for the transfer-only implementation.
        out->limits.maxBoundDescriptorSets = 4;
        out->limits.maxPushConstantsSize = 128;
        out->limits.maxColorAttachments = osvgpu_max_color_attachments;
        out->limits.maxFramebufferWidth = osvgpu_max_framebuffer_dimension;
        out->limits.maxFramebufferHeight = osvgpu_max_framebuffer_dimension;
        out->limits.maxFramebufferLayers = osvgpu_max_framebuffer_layers;
        out->limits.minUniformBufferOffsetAlignment = 4;
        out->limits.minStorageBufferOffsetAlignment = 4;
        out->limits.maxPerStageDescriptorSamplers = 64;
        out->limits.maxPerStageDescriptorUniformBuffers = 64;
        out->limits.maxPerStageDescriptorStorageBuffers = 64;
        out->limits.maxPerStageDescriptorSampledImages = 64;
        out->limits.maxPerStageDescriptorStorageImages = 64;
        out->limits.maxPerStageDescriptorInputAttachments = 64;
        out->limits.maxPerStageResources = 64;
        out->limits.maxDescriptorSetSamplers = 64;
        out->limits.maxDescriptorSetUniformBuffers = 64;
        out->limits.maxDescriptorSetUniformBuffersDynamic = 64;
        out->limits.maxDescriptorSetStorageBuffers = 64;
        out->limits.maxDescriptorSetStorageBuffersDynamic = 64;
        out->limits.maxDescriptorSetSampledImages = 64;
        out->limits.maxDescriptorSetStorageImages = 64;
        out->limits.maxDescriptorSetInputAttachments = 64;
    }
#else
    (void)physical;
#endif
}

// The private WDDM fixture can create view-compatible images for object
// lifecycle tests. It does not establish a production sampling backend.
static constexpr VkImageUsageFlags supported_image_usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
#ifdef OSVGPU_WDDM_FIXTURE
    | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT
#endif
#ifdef OSVGPU_RECORDING_FIXTURE
    | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT
#endif
    ;
#ifdef OSVGPU_WDDM_FIXTURE
static_assert(supported_image_usage & VK_IMAGE_USAGE_SAMPLED_BIT,
    "fixture image usage must support view lifecycle tests");
#else
static_assert(!(supported_image_usage & VK_IMAGE_USAGE_SAMPLED_BIT),
    "production image usage requires a qualified sampling backend");
#endif

static VkQueueFlags physical_shader_queue_flags(VkPhysicalDevice physical, bool indexed,
    bool extended, bool attachment_work, bool uniform, bool raster, bool output, bool depth,
    bool d16_readback, bool *grid, uint32_t required_features2, bool instancing, bool draw_parameters, bool *subgroup,
    bool *large_image, bool *d16_msaa4, uint32_t *features3, bool *tiles,
    bool multiview, bool *spatial_sample,
    bool *full_cube,
    bool *optimal_mips,
    bool *large_render)
{
    if (grid) *grid = false;
    if (subgroup) *subgroup = false;
    if (large_image) *large_image = false;
    if (d16_msaa4) *d16_msaa4 = false;
    if (features3) *features3 = 0;
    if (spatial_sample) *spatial_sample = false;
    if (full_cube) *full_cube = false;
    if (optimal_mips) *optimal_mips = false;
    if (large_render) *large_render = false;
    if (!owns_physical(physical)) return 0;
    const auto &calls = transfer_calls();
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = physical->luid;
    if (calls.open_adapter(&adapter) != STATUS_SUCCESS || !adapter.hAdapter) return 0;
    osvgpu_umd_adapter_info info{};
    D3DKMT_QUERYADAPTERINFO query{};
    query.hAdapter = adapter.hAdapter;
    query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    query.pPrivateDriverData = &info;
    query.PrivateDriverDataSize = sizeof(info);
    const NTSTATUS status = calls.query_adapter(&query);
    const D3DKMT_CLOSEADAPTER close{adapter.hAdapter};
    const NTSTATUS close_status = calls.close_adapter(&close);
    if (close_status != STATUS_SUCCESS) return 0;
    if (status != STATUS_SUCCESS || info.magic != OSVGPU_UMD_ADAPTER_INFO_MAGIC ||
        info.version != OSVGPU_UMD_ADAPTER_INFO_VERSION ||
        !osvgpu_umd_adapter_info_check_size(&info) || info.device_id != 0x26b1)
        return 0;
    if (large_image)
        *large_image = (info.features3 & OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING) != 0;
    if (optimal_mips) *optimal_mips = (info.features3 & OSVGPU_UMD_FEATURE3_SPIRV_MIP_CHAINS) != 0;
    if (full_cube) *full_cube = (info.features3 & OSVGPU_UMD_FEATURE3_FULL_CUBE_BACKING) != 0;
    if (spatial_sample)
        *spatial_sample = (info.features3 & OSVGPU_UMD_FEATURE3_SPIRV_SPATIAL_TEXTURES) != 0;
    if (large_render)
        *large_render = (info.features3 & OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING) &&
            (info.features3 & OSVGPU_UMD_FEATURE3_LARGE_RENDER_TARGET);
    VkQueueFlags flags = 0;
    if ((info.reserved & required_features2) == required_features2 &&
        (info.features & OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS) &&
        (!attachment_work || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK &&
            info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_INDEXED &&
            info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED)) &&
        (!depth || ((info.features & OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY) &&
            (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW) &&
            (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT))) &&
        (!d16_readback || (info.reserved & OSVGPU_UMD_FEATURE2_D16_READBACK)) &&
        (!uniform || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM)) &&
        (!instancing || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_INSTANCING)) &&
        (!draw_parameters || ((info.reserved & OSVGPU_UMD_FEATURE2_SHADER_DRAW_PARAMETERS) &&
            (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_INSTANCING))) &&
        (!multiview || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_INSTANCING &&
                       info.reserved & OSVGPU_UMD_FEATURE2_VULKAN_OCCLUSION)) &&
        (!raster || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE)) &&
        (!output || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE)) &&
        (!indexed || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_INDEXED)) &&
        (!(indexed || extended) || (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED)))
        flags |= VK_QUEUE_GRAPHICS_BIT;
    if (features3 && (flags & VK_QUEUE_GRAPHICS_BIT)) *features3 = info.features3;
    if (d16_msaa4)
        *d16_msaa4 = (flags & VK_QUEUE_GRAPHICS_BIT) &&
            (info.reserved & OSVGPU_UMD_FEATURE2_D16_READBACK) &&
            (info.features3 & OSVGPU_UMD_FEATURE3_D16_MSAA4);
    if (test_compute_queue && (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE)) {
        flags |= VK_QUEUE_COMPUTE_BIT;
        if (tiles) *tiles = (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_TILES) != 0;
        if (grid) *grid = (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_GRID) &&
            !(info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_TILES);
        if (subgroup)
            *subgroup = OSVGPU_INTERNAL_SUBGROUP_BASIC && osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
                (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_TILES) &&
                (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_SUBGROUP);
    }
    return flags;
}

static bool physical_device_group_supported(VkPhysicalDevice physical)
{
    if (!owns_physical(physical) || !physical->instance->device_group_creation_enabled ||
        physical->instance->wsi.surface_enabled)
        return false;
    bool tiles = false;
    const auto queues = physical_shader_queue_flags(physical, false, false, false, false,
        false, false, false, false, nullptr, 0, false, false, nullptr, nullptr, nullptr, nullptr, &tiles);
    return (queues & VK_QUEUE_COMPUTE_BIT) && tiles;
}

static bool physical_instancing_enabled(VkPhysicalDevice physical)
{
    return (physical_shader_queue_flags(physical, true, true, true, false, false, false,
        false, false, nullptr, 0, true) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

static bool physical_graphics_enabled(VkPhysicalDevice physical, bool indexed, bool extended, bool attachment_work, bool uniform, bool raster, bool output)
{
    return (physical_shader_queue_flags(physical, indexed, extended, attachment_work, uniform, raster, output) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

static bool physical_large_render(VkPhysicalDevice physical)
{
    bool large = false;
    return (physical_shader_queue_flags(physical, false, true, false, false, false, false,
        false, false, nullptr, 0, false, false, nullptr, nullptr, nullptr, nullptr, nullptr, false, nullptr,
        nullptr, nullptr, &large) & VK_QUEUE_GRAPHICS_BIT) != 0 && large;
}

static bool physical_shader_draw_parameters(VkPhysicalDevice physical)
{
    return (physical_shader_queue_flags(physical, true, true, true, false, false, false,
        true, false, nullptr, 0, true, true) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

#include "vulkan/draw_extensions.inc"
#include "vulkan/index_type_uint8.inc"
#include "vulkan/global_priority.inc"

#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
static constexpr uint32_t osvgpu_multiview_instance_limit = (1u << 27) - 1;

static bool physical_multiview_supported(VkPhysicalDevice physical)
{
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    return owns_physical(physical) && physical->instance->properties2_enabled &&
        (physical_shader_queue_flags(physical, true, true, true, true,
            false, false, true, true, nullptr, 0, true, false, nullptr, nullptr, nullptr, nullptr, nullptr,
            true) & VK_QUEUE_GRAPHICS_BIT);
#else
    (void)physical;
    return false;
#endif
}
#endif

static bool physical_depth_clip_control(VkPhysicalDevice physical)
{
    return (physical_shader_queue_flags(physical, true, true, true, true, true, true,
        false, false, nullptr, OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_CONTROL) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

static bool physical_depth_clip_enable(VkPhysicalDevice physical)
{
    return (physical_shader_queue_flags(physical, true, true, true, true, true, true,
        false, false, nullptr, OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_ENABLE) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

static bool physical_list_restart(VkPhysicalDevice physical)
{
    return (physical_shader_queue_flags(physical, true, true, true, true, true, true,
        false, false, nullptr, OSVGPU_UMD_FEATURE2_SPIRV_LIST_RESTART) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

static bool physical_depth_enabled(VkPhysicalDevice physical, bool readback, bool *msaa4)
{
    return (physical_shader_queue_flags(physical, true, true, true, false, false, false, true,
        readback, nullptr, 0, false, false, nullptr, nullptr, msaa4) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

// 4x RGBA8 colour render targets and their resolve. The
// winsys gate (rgba8_msaa4): F04-06's 4x D16 path, attachment work and the
// miniport's colour bit.
static bool physical_rgba8_msaa4(VkPhysicalDevice physical)
{
    bool d16 = false;
    uint32_t features3 = 0;
    return (physical_shader_queue_flags(physical, true, true, true, false, false, false, true,
        true, nullptr, 0, false, false, nullptr, nullptr, &d16, &features3) & VK_QUEUE_GRAPHICS_BIT) != 0 &&
        d16 && (features3 & OSVGPU_UMD_FEATURE3_RGBA8_MSAA4);
}

static bool physical_d24s8_supported(VkPhysicalDevice physical)
{
    uint32_t features3 = 0;
    physical_shader_queue_flags(physical, true, true, true, false, false, false,
        true, true, nullptr, 0, false, false, nullptr, nullptr, nullptr, &features3);
    return (features3 & OSVGPU_UMD_FEATURE3_D24S8) != 0;
}

static osvgpu_mip_level depth_attachment_layout(uint32_t format, VkExtent3D extent,
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT)
{
    osvgpu_mip_level level{};
    if (!osvgpu_depth_sample_layout_make(format,
            extent.width, extent.height, samples == VK_SAMPLE_COUNT_4_BIT ? 2u : 1u, &level))
        level.bytes = (level.bytes + 4095u) & ~4095u;
    return level;
}

// Usage of the 4x colour attachments and their 1x optimal peers.
static constexpr VkImageUsageFlags osvgpu_msaa_color_usage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

#ifdef OSVGPU_GDI_PRESENT
static constexpr VkImageUsageFlags gdi_swapchain_usage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
static constexpr uint32_t gdi_min_images = 2;
static constexpr uint32_t gdi_max_images = 8;
static bool gdi_present_capable(VkPhysicalDevice physical)
{
    return physical_graphics_enabled(physical, false, true, true);
}
static bool gdi_swapchain_offer(VkPhysicalDevice physical)
{
    return physical->instance->wsi.surface_enabled && gdi_present_capable(physical);
}
#include "vulkan/surface_identity.inc"
#endif

static bool color_attachment_format(VkFormat format)
{
    return format == VK_FORMAT_R8G8B8A8_UNORM
#ifdef OSVGPU_GDI_PRESENT
        || format == VK_FORMAT_B8G8R8A8_UNORM
#endif
        ;
}

static constexpr VkImageUsageFlags rgba8_usage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT
#endif
    ;
// Transfer destination supports depth clear independently of upload qualification.
static constexpr VkImageUsageFlags d16_usage =
    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
static bool physical_maintenance2_supported(VkPhysicalDevice physical)
{
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    return physical_graphics_enabled(physical, false, true, true, true);
#else
    (void)physical;
    return false;
#endif
}

static bool maintenance2_device_enabled(VkDevice device)
{
#ifdef OSVGPU_WDDM_FIXTURE
    return device != nullptr;
#else
    return device && (device->maintenance2_enabled || osvgpu_device_api_version >= VK_API_VERSION_1_1);
#endif
}

static bool rgba8_extended_attachment(VkFormat format, VkImageCreateFlags flags)
{
    return format == VK_FORMAT_B8G8R8A8_UNORM &&
        flags == (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT);
}
#endif

#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
static bool physical_renderpass2_supported(VkPhysicalDevice physical)
{
    return physical_multiview_supported(physical) && physical_maintenance2_supported(physical);
}
#endif

#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
static bool physical_depth_stencil_resolve_supported(VkPhysicalDevice physical)
{
    bool msaa4 = false;
    return physical_renderpass2_supported(physical) && physical_rgba8_msaa4(physical) &&
        physical_d24s8_supported(physical) && physical_depth_enabled(physical, true, &msaa4) && msaa4;
}
#endif
static bool d16_depth_read_only(VkImageLayout layout)
{
    return layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
}

static bool d16_render_layout([[maybe_unused]] VkDevice device, VkImageLayout layout)
{
    if (layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) return true;
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    return maintenance2_device_enabled(device) &&
        (d16_depth_read_only(layout) ||
         layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL);
#else
    return false;
#endif
}

static bool physical_output_enabled(VkPhysicalDevice physical); // vulkan/output_state.inc
static bool physical_blit_supported(VkPhysicalDevice physical); // vulkan/image_blit.inc

#include "vulkan/linear_format.inc"
#include "vulkan/optimal_color.inc"
#ifdef OSVGPU_GDI_PRESENT
static VkImageUsageFlags gdi_supported_usage(VkPhysicalDevice physical)
{
    const VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    if (physical_optimal_color(physical, format) && physical_optimal_color_target(physical, format))
        return gdi_swapchain_usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return gdi_swapchain_usage;
}
#endif

static VKAPI_ATTR void VKAPI_CALL get_format_properties(
    VkPhysicalDevice physical, VkFormat format, VkFormatProperties *out)
{
    *out = {};
    if (optimal_color_storage_format(format) && physical_optimal_color(physical, format)) {
        out->optimalTilingFeatures = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (optimal_image_usage(physical, format) & VK_IMAGE_USAGE_SAMPLED_BIT) {
            out->optimalTilingFeatures |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
            if (optimal_sampled_linear_format(format))
                out->optimalTilingFeatures |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        }
        if (physical_optimal_color_target(physical, format)) {
            out->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
            if (optimal_color_target_capability(format) != OSVGPU_UMD_FEATURE3_OPTIMAL_32BIT_TARGET &&
                !osvgpu_color_target_typed(optimal_color_target_format(format)).integer)
                out->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
        }
        if (physical_graphics_enabled(physical) && physical_transfer_capabilities(physical,
                OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_BLIT))
            out->optimalTilingFeatures |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    }

    if (storage_image_format(format) && physical_storage_images(physical))
        out->optimalTilingFeatures |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    if (storage_atomic_format(format) && physical_storage_image_atomics(physical))
        out->optimalTilingFeatures |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
            VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT;
    if (format == VK_FORMAT_D24_UNORM_S8_UINT && physical_d24s8_supported(physical))
        out->optimalTilingFeatures |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if (format == VK_FORMAT_D16_UNORM) {
        if (physical_depth_enabled(physical, true))
            out->optimalTilingFeatures |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
        if (out->optimalTilingFeatures || physical_depth_enabled(physical))
            out->optimalTilingFeatures |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    }
    if (format == VK_FORMAT_R8G8B8A8_UNORM && physical_rgba8_msaa4(physical))
        out->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if (format == VK_FORMAT_R8G8B8A8_UNORM && physical_graphics_enabled(physical))
        out->linearTilingFeatures = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if (format == VK_FORMAT_R8G8B8A8_UNORM && physical_output_enabled(physical))
        out->linearTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
#ifdef OSVGPU_GDI_PRESENT
    if (format == VK_FORMAT_B8G8R8A8_UNORM && gdi_present_capable(physical))
        out->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
#endif
    if (format == VK_FORMAT_R32G32B32A32_SFLOAT && physical_graphics_enabled(physical))
        out->bufferFeatures = VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;
    uint32_t texel_buffer_element = 0;
    if (sampled_texel_buffer_format(format, texel_buffer_element) &&
            physical_sampled_supported(physical))
        out->bufferFeatures |= VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
    if (linear_texel_bytes(format) &&
            (format == VK_FORMAT_R8_UNORM || owns_physical(physical))) {
        // RGBA8 adds these to its color attachment bits.
        out->linearTilingFeatures |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (physical_blit_supported(physical))
            out->linearTilingFeatures |= VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if (physical_sampled_supported(physical))
            out->linearTilingFeatures |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
#ifdef OSVGPU_WDDM_FIXTURE
        if (format == VK_FORMAT_R8_UNORM)
            out->linearTilingFeatures |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
#endif
#ifdef OSVGPU_RECORDING_FIXTURE
        out->linearTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
#endif
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL get_image_format_properties(
    VkPhysicalDevice physical, VkFormat format, VkImageType type, VkImageTiling tiling,
    VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *out)
{
    *out = {};
    // main's 1x/4x RGBA8 colour attachment keeps its usages; it is reported below.
    const bool msaa_peer = format == VK_FORMAT_R8G8B8A8_UNORM && type == VK_IMAGE_TYPE_2D && !flags &&
        tiling == VK_IMAGE_TILING_OPTIMAL && !(usage & ~osvgpu_msaa_color_usage) && physical_rgba8_msaa4(physical);
    const bool target = !msaa_peer && (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        physical_optimal_color_target(physical, format);
    const auto allowed_optimal = target ?
        optimal_color_usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT :
        optimal_image_usage(physical, format);
    if (optimal_color_storage_format(format) && type == VK_IMAGE_TYPE_2D &&
        tiling == VK_IMAGE_TILING_OPTIMAL && !flags && usage &&
        // Storage images are not also render targets here.
        !(usage & ~(allowed_optimal | (target ? VkImageUsageFlags{0} : VkImageUsageFlags{VK_IMAGE_USAGE_STORAGE_BIT}))) &&
        (!(usage & VK_IMAGE_USAGE_STORAGE_BIT) ||
            (storage_image_format(format) && physical_storage_images(physical)) ||
            (storage_atomic_format(format) && physical_storage_image_atomics(physical))) &&
        physical_optimal_color(physical, format)) {
        out->maxExtent = target ? graphics_max_extent(true) :
            VkExtent3D{optimal_color_max_extent(format), optimal_color_max_extent(format), 1};
        bool optimal_mips = false;
        if (format == VK_FORMAT_R8G8B8A8_UNORM)
            physical_shader_queue_flags(physical, false, false, false, false, false, false, false, false,
                nullptr, 0, false, false, nullptr, nullptr, nullptr, nullptr, nullptr, false, nullptr, nullptr,
                &optimal_mips);
        out->maxMipLevels = !target && !(usage & VK_IMAGE_USAGE_STORAGE_BIT) && optimal_mips ? optimal_2d_mip_levels : 1u;
        out->maxArrayLayers = 1;
        out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
        out->maxResourceSize = OSVGPU_RESOURCE_MAX_BYTES;
        return VK_SUCCESS;
    }
    // An optimal RGBA8 colour attachment, also a resolve source, at 1x or 4x.
    if (format == VK_FORMAT_R8G8B8A8_UNORM && type == VK_IMAGE_TYPE_2D &&
        tiling == VK_IMAGE_TILING_OPTIMAL && !flags &&
        (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        !(usage & ~osvgpu_msaa_color_usage) && physical_rgba8_msaa4(physical)) {
        out->maxExtent = graphics_max_extent(true);
        out->maxMipLevels = out->maxArrayLayers = 1;
        out->sampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
        const auto largest = rgba8_4x_attachment_desc(
            {out->maxExtent.width, out->maxExtent.height});
        if (!largest.allocation_bytes) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        out->maxResourceSize = largest.allocation_bytes;
        return VK_SUCCESS;
    }
#ifdef OSVGPU_GDI_PRESENT
    const bool gdi_color = format == VK_FORMAT_B8G8R8A8_UNORM &&
        tiling == VK_IMAGE_TILING_OPTIMAL && usage && !(usage & ~gdi_swapchain_usage) &&
        gdi_present_capable(physical);
#else
    const bool gdi_color = false;
#endif
    // A color attachment has its own allocation layout. Every other usage of
    // RGBA8 is a linear transfer image.
    bool rgba8_attachment = format == VK_FORMAT_R8G8B8A8_UNORM && !flags;
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    rgba8_attachment |= physical_maintenance2_supported(physical) && rgba8_extended_attachment(format, flags);
#endif
    const bool rgba_color = rgba8_attachment &&
        tiling == VK_IMAGE_TILING_LINEAR && !(usage & ~rgba8_usage) &&
        (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && physical_graphics_enabled(physical);
    if (type == VK_IMAGE_TYPE_2D && ((gdi_color && !flags) || rgba_color)) {
        // Large render targets are plain linear RGBA8 only.
        const auto ordinary = graphics_max_extent(physical_graphics_enabled(physical, false, true));
        out->maxExtent = rgba_color && format == VK_FORMAT_R8G8B8A8_UNORM && !flags ?
            graphics_color_extent(physical_graphics_enabled(physical, false, true),
                physical_large_render(physical)) : ordinary;
        out->maxMipLevels = out->maxArrayLayers = 1;
        out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
        out->maxResourceSize = osvgpu_wddm_rgba8_attachment_layout(
            out->maxExtent.width, out->maxExtent.height, OSVGPU_LARGE_IMAGE_MAX_BYTES).bytes;
        const bool large_extent = out->maxExtent.width > ordinary.width;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
        // Layer counts multiply the ordinary extent; a large target is bounded
        // by its single-layer size below. A GDI swapchain image has one layer.
        out->maxArrayLayers = rgba_color ? osvgpu_color_attachment_layers : 1u;
        if (large_extent)
            out->maxResourceSize = osvgpu_wddm_rgba8_attachment_layout(
                ordinary.width, ordinary.height).bytes;
        out->maxResourceSize *= out->maxArrayLayers;
#endif
        bool large_layers = false;
        physical_shader_queue_flags(
        physical, false, false, false, false, false, false, false, false, nullptr, 0, false, false, nullptr,
        nullptr, nullptr, nullptr, nullptr, false, nullptr, &large_layers);
        if (large_layers && rgba_color) {
            out->maxArrayLayers = OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS;
            out->maxResourceSize = std::max<VkDeviceSize>(out->maxResourceSize,
                osvgpu_wddm_max_buffer_bytes);
        }
        if (large_extent)
            out->maxResourceSize = std::max<VkDeviceSize>(out->maxResourceSize,
                OSVGPU_LARGE_IMAGE_MAX_BYTES);
        return VK_SUCCESS;
    }
    if (format == VK_FORMAT_D24_UNORM_S8_UINT && type == VK_IMAGE_TYPE_2D &&
        tiling == VK_IMAGE_TILING_OPTIMAL && !flags && usage &&
        !(usage & ~(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) &&
        physical_d24s8_supported(physical)) {
        out->maxExtent = graphics_max_extent(true);
        out->maxMipLevels = out->maxArrayLayers = 1;
        const bool multisample = physical_rgba8_msaa4(physical) &&
            usage == VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        out->sampleCounts = VK_SAMPLE_COUNT_1_BIT | (multisample ? VK_SAMPLE_COUNT_4_BIT : 0);
        out->maxResourceSize = depth_attachment_layout(OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT,
            out->maxExtent, multisample ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT).bytes;
        return VK_SUCCESS;
    }
    bool depth_msaa4 = false;
    if (format == VK_FORMAT_D16_UNORM && type == VK_IMAGE_TYPE_2D &&
        tiling == VK_IMAGE_TILING_OPTIMAL && !flags &&
        usage && !(usage & ~(d16_usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) &&
        physical_depth_enabled(physical, (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0,
            &depth_msaa4)) {
        out->maxExtent = graphics_max_extent(true);
        out->maxMipLevels = out->maxArrayLayers = 1;
        out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
        if (usage == VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT && depth_msaa4)
            out->sampleCounts |= VK_SAMPLE_COUNT_4_BIT;
        // The resource-size bound is independent of the tighter extent limits.
        out->maxResourceSize = VkDeviceSize{1} << 31;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
        out->maxArrayLayers = osvgpu_color_attachment_layers;
#endif
        return VK_SUCCESS;
    }
    const bool cube = flags == VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT && type == VK_IMAGE_TYPE_2D;
    const bool volume = type == VK_IMAGE_TYPE_3D && !flags;
    if ((cube || volume) && tiling == VK_IMAGE_TILING_OPTIMAL &&
        format == VK_FORMAT_R8G8B8A8_UNORM && usage &&
        !(usage & ~optimal_image_usage(physical, format)) && physical_optimal_color(physical, format) &&
        physical_spatial_sampled_supported(physical)) {
        bool optimal_mips = false;
        physical_shader_queue_flags(
        physical, false, false, false, false, false, false, false, false, nullptr, 0, false, false, nullptr,
        nullptr, nullptr, nullptr, nullptr, false, nullptr, nullptr, &optimal_mips);
        if (optimal_mips) {
            const uint32_t edge = cube ? 512u : 128u;
            out->maxExtent = {edge, edge, cube ? 1u : edge};
            out->maxMipLevels = cube ? optimal_cube_mip_levels : optimal_volume_mip_levels;
            out->maxArrayLayers = cube ? 6u : 1u;
            out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
            out->maxResourceSize = OSVGPU_RESOURCE_MAX_BYTES;
            return VK_SUCCESS;
        }
    }
    if (cube || volume) {
        constexpr VkImageUsageFlags transfer =
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (tiling != VK_IMAGE_TILING_LINEAR || !usage ||
            (usage & ~(transfer | VK_IMAGE_USAGE_SAMPLED_BIT)) ||
            !linear_texel_bytes(format))
            return VK_ERROR_FORMAT_NOT_SUPPORTED;
        bool large_image = false;
        bool full_cube = false;
        physical_shader_queue_flags(
            physical, false, false, false, false, false, false, false, false, nullptr, 0, false, false,
            nullptr, &large_image, nullptr, nullptr, nullptr, false, nullptr, &full_cube);
        const bool sampled = (usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0;
        if (!large_image || (sampled && !physical_spatial_sampled_supported(physical)))
            return VK_ERROR_FORMAT_NOT_SUPPORTED;
        const uint32_t edge = cube ? (full_cube ? full_cube_dimension : transfer_image_cube_limit) :
            transfer_image_3d_limit;
        out->maxExtent = {edge, edge, cube ? 1u : edge};
        out->maxMipLevels = 1;
        out->maxArrayLayers = cube ? transfer_image_cube_faces : 1u;
        out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
        out->maxResourceSize = cube && full_cube ? OSVGPU_FULL_CUBE_MAX_BYTES : OSVGPU_LARGE_IMAGE_MAX_BYTES;
        return VK_SUCCESS;
    }
    // Sampled linear images: 2D, without host transfer, whose MEMCPY form
    // needs the tight rows these images do not have.
    const bool sampled = (usage & VK_IMAGE_USAGE_SAMPLED_BIT) && physical &&
        physical->instance && owns_physical(physical) &&
        physical_sampled_supported(physical);
    const VkImageUsageFlags allowed_usage = supported_image_usage |
        (sampled ? VK_IMAGE_USAGE_SAMPLED_BIT : 0);
    if (!physical || !physical->instance ||
        !owns_physical(physical) ||
        !linear_texel_bytes(format) ||
        // Without the sampled path only R8 has the fixture's private usage.
        (!sampled && format != VK_FORMAT_R8_UNORM && (usage & VK_IMAGE_USAGE_SAMPLED_BIT)) ||
        (sampled && (type != VK_IMAGE_TYPE_2D || (usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT))) ||
        (type != VK_IMAGE_TYPE_1D && type != VK_IMAGE_TYPE_2D) ||
        tiling != VK_IMAGE_TILING_LINEAR || !usage || flags ||
        ((usage & ~allowed_usage) &&
            ((usage & ~(allowed_usage | VK_IMAGE_USAGE_HOST_TRANSFER_BIT)) ||
                !physical_host_image_copy_supported(physical))))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    bool large_image = false, large_layers = false;
    if (!(usage & VK_IMAGE_USAGE_SAMPLED_BIT))
        physical_shader_queue_flags(physical, false, false, false, false, false, false,
            false, false, nullptr, 0, false, false, nullptr, &large_image, nullptr, nullptr, nullptr, false, nullptr,
            &large_layers);
    const uint32_t byte_limit = large_image ? OSVGPU_LARGE_IMAGE_MAX_BYTES : osvgpu_wddm_max_buffer_bytes;
    // One axis can use the whole byte limit.
    const uint32_t texels = byte_limit / linear_texel_bytes(format);
    out->maxExtent = {texels, texels, 1};
    if (sampled)
        out->maxExtent = {std::min<uint32_t>(texels, OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION),
            std::min<uint32_t>(texels, OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION), 1};
    if (type == VK_IMAGE_TYPE_1D) out->maxExtent.height = 1;
    out->maxMipLevels = 1;
    constexpr VkImageUsageFlags transfer_usage =
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    out->maxArrayLayers = large_layers && type == VK_IMAGE_TYPE_2D &&
        format == VK_FORMAT_R8G8B8A8_UNORM && !(usage & ~transfer_usage) ?
        OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS : 1u;
    out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
    out->maxResourceSize = byte_limit;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL get_queue_family_properties(
    VkPhysicalDevice physical, uint32_t *count, VkQueueFamilyProperties *out)
{
#if defined(_WIN32) && (defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY))
    if (owns_physical(physical)) {
        if (!out) { *count = 1; return; }
        if (!*count) return;
        out[0] = {};
        out[0].queueFlags = VK_QUEUE_TRANSFER_BIT;
        out[0].queueFlags |= physical_shader_queue_flags(physical);
#ifdef OSVGPU_RECORDING_FIXTURE
        out[0].queueFlags |= VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
#endif
        out[0].queueCount = 1;
        out[0].minImageTransferGranularity = {1, 1, 1};
        out[0].timestampValidBits = physical_timestamps_enabled(physical) ? 64 : 0;
        *count = 1;
        return;
    }
#else
    (void)physical; (void)out;
#endif
    *count = 0;
}

static VKAPI_ATTR void VKAPI_CALL get_memory_properties(
    VkPhysicalDevice physical, VkPhysicalDeviceMemoryProperties *out)
{
    *out = {};
#ifdef _WIN32
    if (physical && physical->instance &&
        owns_physical(physical)) {
        out->memoryTypeCount = 1;
        /* One snooped system-memory type. Vulkan requires a DEVICE_LOCAL type
         * and heap; this is the only (hence most device-efficient) one. */
        out->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        out->memoryTypes[0].heapIndex = 0;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        if (physical_win32_texture(physical)) {
            out->memoryTypeCount = 2;
            out->memoryTypes[1] = out->memoryTypes[0];
            out->memoryTypes[win32_texture_memory_type].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            out->memoryTypes[win32_texture_memory_type].heapIndex = 0;
        }
#endif
        out->memoryHeapCount = 1;
        out->memoryHeaps[0].size = osvgpu_memory_heap_bytes;
        out->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    }
#else
    (void)physical;
#endif
}

static VKAPI_ATTR void VKAPI_CALL get_sparse_image_format_properties(
    VkPhysicalDevice, VkFormat, VkImageType, VkSampleCountFlagBits,
    VkImageUsageFlags, VkImageTiling, uint32_t *count, VkSparseImageFormatProperties *)
{
    *count = 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_base_device_extensions(
    VkPhysicalDevice physical, const char *layer, uint32_t *count,
    VkExtensionProperties *out)
{
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    if (!physical) return VK_ERROR_INITIALIZATION_FAILED;
    constexpr uint32_t base_extension_count = 15
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
        + 3
#endif
        ;
    const uint32_t listed_count = base_extension_count +
        (physical_copy_commands2_supported(physical) ? 3u : 0u);
    const uint32_t versions[] = { VK_KHR_MAINTENANCE1_SPEC_VERSION,
        VK_KHR_BIND_MEMORY_2_SPEC_VERSION, VK_KHR_GET_MEMORY_REQUIREMENTS_2_SPEC_VERSION,
        VK_EXT_TOOLING_INFO_SPEC_VERSION,
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_SPEC_VERSION, VK_KHR_MAP_MEMORY_2_SPEC_VERSION,
        VK_EXT_PRIVATE_DATA_SPEC_VERSION, VK_KHR_DEFERRED_HOST_OPERATIONS_SPEC_VERSION,
        VK_KHR_MAINTENANCE3_SPEC_VERSION,
        VK_EXT_MEMORY_PRIORITY_SPEC_VERSION,
        VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_SPEC_VERSION, VK_AMD_BUFFER_MARKER_SPEC_VERSION,
        VK_EXT_MEMORY_BUDGET_SPEC_VERSION, VK_KHR_DEDICATED_ALLOCATION_SPEC_VERSION
        , VK_KHR_TIMELINE_SEMAPHORE_SPEC_VERSION
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
        , VK_EXT_EXTENDED_DYNAMIC_STATE_SPEC_VERSION,
        VK_EXT_EXTENDED_DYNAMIC_STATE_2_SPEC_VERSION,
        VK_EXT_EXTENDED_DYNAMIC_STATE_3_SPEC_VERSION
#endif
        , VK_KHR_COPY_COMMANDS_2_SPEC_VERSION,
        VK_KHR_FORMAT_FEATURE_FLAGS_2_SPEC_VERSION, VK_EXT_HOST_IMAGE_COPY_SPEC_VERSION
    };
    const char *names[] = { VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_EXT_TOOLING_INFO_EXTENSION_NAME,
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME,
        VK_EXT_PRIVATE_DATA_EXTENSION_NAME,
        VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
        VK_KHR_MAINTENANCE3_EXTENSION_NAME,
        VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME,
        VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME,
        VK_AMD_BUFFER_MARKER_EXTENSION_NAME,
        VK_EXT_MEMORY_BUDGET_EXTENSION_NAME, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME
        , VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
        , VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
#endif
        , VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME,
        VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME, VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME
    };
    static_assert(std::size(names) == base_extension_count + 3 &&
        std::size(versions) == base_extension_count + 3, "one version for each name");
    // Every entry passes the instance dependency filter. Extensions that depend
    // on what the miniport offers follow the fixed list.
    const uint32_t capacity = out ? *count : 0;
    uint32_t total = 0;
    const auto append = [&](const VkExtensionProperties &entry) {
        if (total < capacity) out[total] = entry;
        ++total;
    };
    const auto list = [&](const VkExtensionProperties &entry) {
        if (device_extension_dependencies_met(physical->instance, entry.extensionName))
            append(entry);
    };
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (physical_win32_texture(physical)) {
        list({VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_SPEC_VERSION});
        list({VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_WIN32_SPEC_VERSION});
    }
    if (physical_win32_fence(physical)) {
        list({VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_SPEC_VERSION});
        list({VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_SPEC_VERSION});
    }
#endif
    if (physical_depth_clip_control(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
        entry.specVersion = VK_EXT_DEPTH_CLIP_CONTROL_SPEC_VERSION;
        list(entry);
    }
    if (physical_depth_clip_enable(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME);
        entry.specVersion = VK_EXT_DEPTH_CLIP_ENABLE_SPEC_VERSION;
        list(entry);
    }
    if (physical_list_restart(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME);
        entry.specVersion = VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_SPEC_VERSION;
        list(entry);
    }
    if (physical_index_type_uint8(physical)) {
        for (const auto &extension : index_type_uint8_extensions) {
            VkExtensionProperties entry{};
            std::strcpy(entry.extensionName, extension.name);
            entry.specVersion = extension.spec_version;
            list(entry);
        }
    }
    for (uint32_t i = 0; i < listed_count; ++i) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, names[i]);
        entry.specVersion = versions[i];
        list(entry);
    }
    for (const auto &extension : global_priority_extensions) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, extension.name);
        entry.specVersion = extension.spec_version;
        list(entry);
    }
    // vkCreateImage and the image format query skip VkImageFormatListCreateInfo:
    // images are not format-mutable, so a view has the image's format anyway.
    {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);
        entry.specVersion = VK_KHR_IMAGE_FORMAT_LIST_SPEC_VERSION;
        list(entry);
    }
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (physical_multiview_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_MULTIVIEW_EXTENSION_NAME);
        entry.specVersion = VK_KHR_MULTIVIEW_SPEC_VERSION;
        list(entry);
    }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (physical_maintenance2_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_MAINTENANCE_2_EXTENSION_NAME);
        entry.specVersion = VK_KHR_MAINTENANCE_2_SPEC_VERSION;
        list(entry);
    }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (physical_renderpass2_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
        entry.specVersion = VK_KHR_CREATE_RENDERPASS_2_SPEC_VERSION;
        list(entry);
    }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (physical_depth_stencil_resolve_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);
        entry.specVersion = VK_KHR_DEPTH_STENCIL_RESOLVE_SPEC_VERSION;
        list(entry);
    }
#endif

#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (physical_depth_stencil_resolve_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
        entry.specVersion = VK_KHR_DYNAMIC_RENDERING_SPEC_VERSION;
        list(entry);
    }
#endif
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
    if (raster_extension_available(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
        entry.specVersion = VK_EXT_EXTENDED_DYNAMIC_STATE_SPEC_VERSION;
        list(entry);
        if (physical_output_enabled(physical)) {
            std::strcpy(entry.extensionName, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
            entry.specVersion = VK_EXT_EXTENDED_DYNAMIC_STATE_2_SPEC_VERSION;
            list(entry);
        }
    }
#endif
#ifdef OSVGPU_RECORDING_FIXTURE
    // The mock device lists these on every instance and judges their
    // dependencies, which a 1.1 instance can satisfy, in vkCreateDevice
    // (vulkan/recording_profile.inc). The shipped ICD has no such rows.
    for (const auto &extra : osvgpu_profile_extensions) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, extra.name);
        entry.specVersion = extra.spec_version;
        append(entry);
    }
#else
    (void)append;
#endif
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (physical_push_descriptor_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
        entry.specVersion = VK_KHR_PUSH_DESCRIPTOR_SPEC_VERSION;
        list(entry);
    }
#endif
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE)
    {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_VALIDATION_CACHE_EXTENSION_NAME);
        entry.specVersion = VK_EXT_VALIDATION_CACHE_SPEC_VERSION;
        list(entry);
    }
#endif
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE) && !defined(OSVGPU_DEBUG_REPORT_MUTED_FIXTURE)
    {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_DEBUG_MARKER_EXTENSION_NAME);
        entry.specVersion = VK_EXT_DEBUG_MARKER_SPEC_VERSION;
        list(entry);
    }
#endif
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE)
    // vulkan/synchronization2.inc: offered with graphics.
    if (physical_graphics_enabled(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
        entry.specVersion = VK_KHR_SYNCHRONIZATION_2_SPEC_VERSION;
        list(entry);
    }
#endif
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (physical_calibrated_timestamps_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        entry.specVersion = VK_EXT_CALIBRATED_TIMESTAMPS_SPEC_VERSION;
        list(entry);
        std::strcpy(entry.extensionName, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        entry.specVersion = VK_KHR_CALIBRATED_TIMESTAMPS_SPEC_VERSION;
        list(entry);
    }
#endif
#ifdef _WIN32
    if (physical->has_pci_address) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME);
        entry.specVersion = VK_EXT_PCI_BUS_INFO_SPEC_VERSION;
        list(entry);
    }
    if (physical_graphics_enabled(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME);
        entry.specVersion = VK_EXT_HOST_QUERY_RESET_SPEC_VERSION;
        list(entry);
    }
    if (physical_graphics_enabled(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME);
        entry.specVersion = VK_EXT_PIPELINE_CREATION_FEEDBACK_SPEC_VERSION;
        list(entry);
    }
    if (physical_device_group_supported(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_DEVICE_GROUP_EXTENSION_NAME);
        entry.specVersion = VK_KHR_DEVICE_GROUP_SPEC_VERSION;
        list(entry);
    }
    for (uint32_t i = 0; i < physical_restriction_extension_count(physical); ++i) {
        VkExtensionProperties entry{};
        write_restriction_extension(i, entry);
        list(entry);
    }
#ifdef OSVGPU_GDI_PRESENT
    if (gdi_swapchain_offer(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        entry.specVersion = VK_KHR_SWAPCHAIN_SPEC_VERSION;
        list(entry);
    }
#endif
    if (osvgpu_draw_capable(physical))
        for (const auto &extension : osvgpu_draw_extension_table) {
            if (extension.bit == osvgpu_draw_ext_shader_parameters &&
                !physical_shader_draw_parameters(physical)) continue;
            VkExtensionProperties entry{};
            std::strcpy(entry.extensionName, extension.name);
            entry.specVersion = extension.spec_version;
            list(entry);
        }
    // The shader compiler admits NonSemantic.* instruction sets, which change
    // nothing (compiler/osvgpu_spirv.inc).
    if (physical_graphics_enabled(physical)) {
        VkExtensionProperties entry{};
        std::strcpy(entry.extensionName, VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME);
        entry.specVersion = VK_KHR_SHADER_NON_SEMANTIC_INFO_SPEC_VERSION;
        list(entry);
    }
#endif
    if (!out) {
        *count = total;
        return VK_SUCCESS;
    }
    *count = capacity < total ? capacity : total;
    return capacity < total ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_device_extensions(
    VkPhysicalDevice physical, const char *layer, uint32_t *count,
    VkExtensionProperties *out)
{
    // Each of these extensions depends on VK_KHR_get_physical_device_properties2:
    // on an instance that did not enable it they are unsupported.
    const bool offered = count && !layer && physical && physical_graphics_enabled(physical) &&
        physical->instance->properties2_enabled;
    return osvgpu_enumerate_with_introspection(enumerate_base_device_extensions, offered,
        physical, layer, count, out);
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_device_layers(
    VkPhysicalDevice, uint32_t *count, VkLayerProperties *)
{
    return enumerate_instance_layers(count, nullptr);
}

#ifdef _WIN32
static VKAPI_ATTR void VKAPI_CALL get_device_queue(VkDevice device,
    uint32_t family, uint32_t index, VkQueue *out)
{
    if (!out) return;
    *out = device && family == 0 && index == 0 ? &device->queue : VK_NULL_HANDLE;
}

static VKAPI_ATTR void VKAPI_CALL get_device_queue2(VkDevice device,
    const VkDeviceQueueInfo2 *info, VkQueue *out)
{
    if (!out) return;
    *out = VK_NULL_HANDLE;
    if (info && info->sType == VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2 &&
        !info->pNext && !info->flags)
        get_device_queue(device, info->queueFamilyIndex, info->queueIndex, out);
}

#ifdef OSVGPU_WDDM_FIXTURE
// The 1.0 device does not dispatch vkGetDeviceQueue2; tests call it directly.
extern "C" PFN_vkGetDeviceQueue2 osvgpu_vulkan_fixture_device_queue2()
{
    return get_device_queue2;
}
#endif

static VkFence find_fence(VkDevice device, VkFence fence)
{
    for (VkFence item = device ? device->fences : nullptr; item; item = item->next)
        if (item == fence) return item;
    return nullptr;
}

static VkSemaphore find_semaphore(VkDevice device, VkSemaphore semaphore)
{
    for (VkSemaphore item = device ? device->semaphores : nullptr;
         item; item = item->next)
        if (item == semaphore) return item;
    return nullptr;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_fence(VkDevice device,
    const VkFenceCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkFence *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_FENCE_CREATE_INFO ||
        info->pNext || (info->flags & ~VK_FENCE_CREATE_SIGNALED_BIT) ||
        !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *fence = allocate_vulkan_object<VkFence_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!fence) return VK_ERROR_OUT_OF_HOST_MEMORY;
    fence->owner = device;
    fence->signaled = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
    if (allocator) fence->allocator = *allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    fence->next = device->fences;
    device->fences = fence;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = fence;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_fence(VkDevice device, VkFence fence,
    const VkAllocationCallbacks *)
{
    if (!device || !fence) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkFence found = find_fence(device, fence);
    if (!found || found->in_flight) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->fences;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_FENCE,
        debug_utils_handle_key(found));
    free_vulkan_object(found, found->allocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_fence_status(VkDevice device, VkFence fence)
{
    if (!device || !fence) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockShared(&device->sync_lock);
    VkFence found = find_fence(device, fence);
    const VkResult status = !found ? VK_ERROR_INITIALIZATION_FAILED :
        found->signaled ? VK_SUCCESS :
        device->lost ? VK_ERROR_DEVICE_LOST : VK_NOT_READY;
    ReleaseSRWLockShared(&device->sync_lock);
    return status;
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_fences(VkDevice device,
    uint32_t count, const VkFence *fences)
{
    if (!device || !count || !fences) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (uint32_t i = 0; i < count; ++i) {
        VkFence fence = find_fence(device, fences[i]);
        if (!fence || fence->in_flight) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    for (uint32_t i = 0; i < count; ++i)
        find_fence(device, fences[i])->signaled = false;
    WakeAllConditionVariable(&device->sync_changed);
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static bool fence_wait_condition(VkDevice device, uint32_t count,
    const VkFence *fences, bool wait_all)
{
    uint32_t signaled = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (find_fence(device, fences[i])->signaled) ++signaled;
    return wait_all ? signaled == count : signaled != 0;
}

#ifdef OSVGPU_WDDM_FIXTURE
static HANDLE fixture_fence_wait_entered;
extern "C" void osvgpu_vulkan_fixture_observe_fence_wait(HANDLE event)
{
    fixture_fence_wait_entered = event;
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL wait_for_fences(VkDevice device,
    uint32_t count, const VkFence *fences, VkBool32 wait_all, uint64_t timeout_ns)
{
    if (!device || !count || !fences ||
        (wait_all != VK_FALSE && wait_all != VK_TRUE))
        return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (uint32_t i = 0; i < count; ++i) {
        if (!find_fence(device, fences[i])) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    if (fence_wait_condition(device, count, fences, wait_all == VK_TRUE)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_SUCCESS;
    }
    if (device->lost) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
    if (!timeout_ns) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_TIMEOUT;
    }
    const bool infinite = timeout_ns == UINT64_MAX;
    const ULONGLONG start_ms = GetTickCount64();
    for (;;) {
        DWORD wait_ms = INFINITE;
        if (!infinite) {
            const ULONGLONG elapsed_ms = GetTickCount64() - start_ms;
            if (elapsed_ms > timeout_ns / 1000000ull) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
            const uint64_t elapsed_ns = static_cast<uint64_t>(elapsed_ms) * 1000000ull;
            const uint64_t remaining_ns = timeout_ns - elapsed_ns;
            if (!remaining_ns) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
            uint64_t remaining_ms = remaining_ns / 1000000ull +
                ((remaining_ns % 1000000ull) != 0);
            if (!remaining_ms) remaining_ms = 1;
            if (remaining_ms >= INFINITE) remaining_ms = INFINITE - 1u;
            wait_ms = static_cast<DWORD>(remaining_ms);
        }
#ifdef OSVGPU_WDDM_FIXTURE
        if (fixture_fence_wait_entered) SetEvent(fixture_fence_wait_entered);
#endif
        const BOOL awakened = SleepConditionVariableSRW(&device->sync_changed,
            &device->sync_lock, wait_ms, 0);
        const DWORD error = awakened ? ERROR_SUCCESS : GetLastError();
        if (!awakened && error != ERROR_TIMEOUT) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_UNKNOWN;
        }
        if (fence_wait_condition(device, count, fences, wait_all == VK_TRUE)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_SUCCESS;
        }
        if (device->lost) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_DEVICE_LOST;
        }
        if (!awakened && !infinite) {
            const ULONGLONG elapsed_ms = GetTickCount64() - start_ms;
            if (elapsed_ms > timeout_ns / 1000000ull ||
                static_cast<uint64_t>(elapsed_ms) * 1000000ull >= timeout_ns) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
        }
    }
}

#include "vulkan/create_chain.inc"

static bool timeline_semaphore_pending(VkDevice device, VkSemaphore semaphore);
#include "vulkan/win32_sync.inc"

static VKAPI_ATTR VkResult VKAPI_CALL create_semaphore(VkDevice device,
    const VkSemaphoreCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkSemaphore *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO ||
        info->flags || !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    bool timeline = false;
    uint64_t initial_value = 0;
    VkExternalSemaphoreHandleTypeFlags export_types = 0;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    const VkExportSemaphoreWin32HandleInfoKHR *win32 = nullptr;
#endif
    const auto chain_result = walk_create_info_chain(info->pNext, [&](const VkBaseInStructure &node) {
        if (node.sType == VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO) {
            export_types = reinterpret_cast<const VkExportSemaphoreCreateInfo &>(node).handleTypes;
            return VK_SUCCESS;
        }
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        if (node.sType == VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR)
            win32 = &reinterpret_cast<const VkExportSemaphoreWin32HandleInfoKHR &>(node);
#endif
        if (node.sType != VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) return VK_SUCCESS;
        if (!device->timeline_semaphore_extension_enabled) return VK_ERROR_EXTENSION_NOT_PRESENT;
        const auto &type = reinterpret_cast<const VkSemaphoreTypeCreateInfo &>(node);
        if (type.semaphoreType != VK_SEMAPHORE_TYPE_BINARY &&
            type.semaphoreType != VK_SEMAPHORE_TYPE_TIMELINE)
            return VK_ERROR_INITIALIZATION_FAILED;
        timeline = type.semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE;
        initial_value = type.initialValue;
        if (timeline && !device->timeline_semaphore_enabled)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        return !timeline && initial_value ? VK_ERROR_VALIDATION_FAILED : VK_SUCCESS;
    });
    if (chain_result != VK_SUCCESS) return chain_result;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if ((export_types && (!device->external_semaphore_win32_enabled ||
            !timeline || export_types != win32_fence_type)) || (win32 && !export_types))
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
#else
    if (export_types) return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
    auto *semaphore = allocate_vulkan_object<VkSemaphore_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!semaphore) return VK_ERROR_OUT_OF_HOST_MEMORY;
    semaphore->owner = device;
    semaphore->timeline = timeline;
    semaphore->value = initial_value;
    semaphore->signaled = false;
    if (allocator) semaphore->allocator = *allocator;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (timeline) {
        const auto status = create_monitored_timeline(device, semaphore, initial_value, export_types != 0, win32);
        if (status != VK_SUCCESS) {
            release_win32_semaphore(semaphore);
            free_vulkan_object(semaphore, semaphore->allocator);
            return status;
        }
    }
#endif
    AcquireSRWLockExclusive(&device->sync_lock);
    semaphore->next = device->semaphores;
    device->semaphores = semaphore;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = semaphore;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL get_semaphore_counter_value(
    VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
    if (!value) return VK_ERROR_INITIALIZATION_FAILED;
    *value = 0;
    if (!device || !semaphore) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockShared(&device->sync_lock);
    VkSemaphore found = find_semaphore(device, semaphore);
    const VkResult result = !found || !found->timeline ?
        VK_ERROR_INITIALIZATION_FAILED : device->lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    if (result == VK_SUCCESS) *value = read_timeline_value(found);
    ReleaseSRWLockShared(&device->sync_lock);
    return result;
}

static void progress_timeline_queue(VkDevice device);
static uint64_t next_queued_timeline_signal(VkDevice device, VkSemaphore semaphore);
static bool timeline_semaphore_pending(VkDevice device, VkSemaphore semaphore);
static void release_submission_layouts(osvgpu_submission &submission, bool retire);
static void release_submission_commands(osvgpu_submission &submission, bool retire);
static void release_submission_staging(VkDevice device, osvgpu_submission &submission);
static VkResult validate_recorded_stream(VkDevice device, osvgpu_submission &submission,
    VkCommandBuffer buffer, const VkRecordedCommand *pass);
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
static bool validate_dynamic_batch_buffer(VkCommandBuffer buffer, bool &suspended,
    osvgpu_render_scope &pending);
#endif
static VkResult pin_recorded_stream_resources(osvgpu_submission &submission,
    VkCommandBuffer buffer);
static void retry_device_image_destroys(VkDevice device);
static void retry_device_event_destroys(VkDevice device);
static void finish_timeline_progress(VkDevice device);

static VKAPI_ATTR VkResult VKAPI_CALL signal_semaphore(
    VkDevice device, const VkSemaphoreSignalInfo *info)
{
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO ||
        info->pNext || !info->semaphore)
        return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkSemaphore found = find_semaphore(device, info->semaphore);
    if (!found || !found->timeline || found->reservation) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (device->lost) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
    if (info->value <= read_timeline_value(found)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_VALIDATION_FAILED;
    }
    const uint64_t queued_signal = next_queued_timeline_signal(device, found);
    if (queued_signal && info->value >= queued_signal) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_VALIDATION_FAILED;
    }
    if (!publish_timeline_value(device, found, info->value)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
#ifdef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    const bool owns_timeline_progress = !device->queue_busy && !device->timeline_progressing;
    progress_timeline_queue(device);
#else
    device->timeline_progress_requested = true;
#endif
    WakeAllConditionVariable(&device->sync_changed);
    const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
#ifdef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    if (owns_timeline_progress) finish_timeline_progress(device);
#endif
    ReleaseSRWLockExclusive(&device->sync_lock);
    return result;
}

static bool timeline_wait_condition(VkDevice device, const VkSemaphoreWaitInfo *info,
    bool wait_all)
{
    uint32_t reached = 0;
    for (uint32_t i = 0; i < info->semaphoreCount; ++i) {
        VkSemaphore semaphore = find_semaphore(device, info->pSemaphores[i]);
        if (read_timeline_value(semaphore) >= info->pValues[i]) ++reached;
    }
    return wait_all ? reached == info->semaphoreCount : reached != 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL wait_semaphores(VkDevice device,
    const VkSemaphoreWaitInfo *info, uint64_t timeout_ns)
{
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO ||
        info->pNext || !info->semaphoreCount || !info->pSemaphores || !info->pValues ||
        (info->flags & ~VK_SEMAPHORE_WAIT_ANY_BIT))
        return VK_ERROR_INITIALIZATION_FAILED;
    const bool wait_all = (info->flags & VK_SEMAPHORE_WAIT_ANY_BIT) == 0;
    AcquireSRWLockExclusive(&device->sync_lock);
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    bool external_wait = false;
#endif
    for (uint32_t i = 0; i < info->semaphoreCount; ++i) {
        VkSemaphore semaphore = find_semaphore(device, info->pSemaphores[i]);
        if (!semaphore || !semaphore->timeline) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        external_wait |= semaphore->external_handle != nullptr;
#endif
        for (uint32_t j = 0; j < i; ++j) {
            if (info->pSemaphores[j] == info->pSemaphores[i]) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
    }
    if (timeline_wait_condition(device, info, wait_all)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_SUCCESS;
    }
    if (device->lost) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
    if (!timeout_ns) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_TIMEOUT;
    }
    const bool infinite = timeout_ns == UINT64_MAX;
    const ULONGLONG start_ms = GetTickCount64();
    for (;;) {
        DWORD wait_ms = INFINITE;
        if (!infinite) {
            const ULONGLONG elapsed_ms = GetTickCount64() - start_ms;
            if (elapsed_ms > timeout_ns / 1000000ull) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
            const uint64_t elapsed_ns = static_cast<uint64_t>(elapsed_ms) * 1000000ull;
            const uint64_t remaining_ns = timeout_ns - elapsed_ns;
            if (!remaining_ns) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
            uint64_t remaining_ms = remaining_ns / 1000000ull +
                ((remaining_ns % 1000000ull) != 0);
            if (remaining_ms >= INFINITE) remaining_ms = INFINITE - 1u;
            wait_ms = static_cast<DWORD>(remaining_ms);
        }
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        if (external_wait && wait_ms > 2) wait_ms = 2;
#endif
        const BOOL awakened = SleepConditionVariableSRW(&device->sync_changed,
            &device->sync_lock, wait_ms, 0);
        const DWORD error = awakened ? ERROR_SUCCESS : GetLastError();
        if (!awakened && error != ERROR_TIMEOUT) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_UNKNOWN;
        }
        if (timeline_wait_condition(device, info, wait_all)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_SUCCESS;
        }
        if (device->lost) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_DEVICE_LOST;
        }
        if (!awakened && !infinite) {
            const ULONGLONG elapsed_ms = GetTickCount64() - start_ms;
            if (elapsed_ms > timeout_ns / 1000000ull ||
                static_cast<uint64_t>(elapsed_ms) * 1000000ull >= timeout_ns) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
        }
    }
}

static VKAPI_ATTR void VKAPI_CALL destroy_semaphore(VkDevice device,
    VkSemaphore semaphore, const VkAllocationCallbacks *)
{
    if (!device || !semaphore) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkSemaphore found = find_semaphore(device, semaphore);
    if (!found || found->reservation
        || timeline_semaphore_pending(device, found)
        ) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->semaphores;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_SEMAPHORE,
        debug_utils_handle_key(found));
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    release_win32_semaphore(found);
#endif
    free_vulkan_object(found, found->allocator);
}

static VkEvent find_event(VkDevice device, VkEvent event)
{
    for (VkEvent item = device ? device->events : VK_NULL_HANDLE; item; item = item->next)
        if (item == event) return item;
    return VK_NULL_HANDLE;
}

static bool event_allocator_valid(const VkAllocationCallbacks *allocator)
{
    return !allocator || (allocator->pfnAllocation && allocator->pfnReallocation &&
        allocator->pfnFree &&
        (!!allocator->pfnInternalAllocation == !!allocator->pfnInternalFree));
}

static VkAllocationCallbacks effective_event_allocator(VkDevice device,
    const VkAllocationCallbacks *allocator)
{
    if (allocator) return *allocator;
    if (device && device->allocator.pfnAllocation) return device->allocator;
    if (device && device->physical && device->physical->instance)
        return device->physical->instance->allocator;
    return {};
}

static bool event_destroy_allocator_valid(bool has_explicit_allocator,
    const VkAllocationCallbacks *provided)
{
    // Compatibility means reciprocal cross-free ability and is an application
    // contract; callback and pUserData identity cannot establish it.
    return has_explicit_allocator ? provided && event_allocator_valid(provided) :
        provided == nullptr;
}

static bool valid_shader_module_allocator(const VkAllocationCallbacks *allocator);

// Largest accepted |mipLodBias|; the Vulkan required limit.
static constexpr float osvgpu_max_sampler_lod_bias = 2.0f;

#include "vulkan/debug_marker.inc"
#ifndef OSVGPU_RECORDING_FIXTURE
#include "vulkan/core11_optional_features.inc"
#endif
#include "vulkan/validation_cache.inc"

static bool sampler_info_valid(VkDevice device, const VkSamplerCreateInfo *info,
    const VkDebugUtilsObjectNameInfoEXT **debug_name)
{
    if (!info || info->sType != VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO ||
        !skip_create_info_chain(info->pNext, device, debug_name) || info->flags ||
        info->magFilter < VK_FILTER_NEAREST || info->magFilter > VK_FILTER_LINEAR ||
        info->minFilter < VK_FILTER_NEAREST || info->minFilter > VK_FILTER_LINEAR ||
        (info->mipmapMode != VK_SAMPLER_MIPMAP_MODE_NEAREST &&
            info->mipmapMode != VK_SAMPLER_MIPMAP_MODE_LINEAR) ||
        info->addressModeU < VK_SAMPLER_ADDRESS_MODE_REPEAT ||
        info->addressModeU > VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE ||
        info->addressModeV < VK_SAMPLER_ADDRESS_MODE_REPEAT ||
        info->addressModeV > VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE ||
        info->addressModeW < VK_SAMPLER_ADDRESS_MODE_REPEAT ||
        info->addressModeW > VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE ||
        (info->compareEnable && (info->compareOp < VK_COMPARE_OP_NEVER ||
            info->compareOp > VK_COMPARE_OP_ALWAYS)) ||
        ((info->addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
            info->addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
            info->addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER) &&
            (info->borderColor < VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK ||
                info->borderColor > VK_BORDER_COLOR_INT_OPAQUE_WHITE)) ||
        (info->anisotropyEnable != VK_FALSE && info->anisotropyEnable != VK_TRUE) ||
        (info->compareEnable != VK_FALSE && info->compareEnable != VK_TRUE) ||
        (info->unnormalizedCoordinates != VK_FALSE &&
            info->unnormalizedCoordinates != VK_TRUE) ||
        info->minLod > info->maxLod || info->mipLodBias != info->mipLodBias ||
        info->mipLodBias > osvgpu_max_sampler_lod_bias ||
        info->mipLodBias < -osvgpu_max_sampler_lod_bias ||
        info->minLod != info->minLod || info->maxLod != info->maxLod ||
        (info->anisotropyEnable && (info->maxAnisotropy < 1.0f ||
            info->maxAnisotropy != info->maxAnisotropy)) ||
        (info->unnormalizedCoordinates && (info->minFilter != info->magFilter ||
            info->mipmapMode != VK_SAMPLER_MIPMAP_MODE_NEAREST ||
            info->minLod != 0.0f || info->maxLod != 0.0f || info->anisotropyEnable ||
            info->compareEnable ||
            (info->addressModeU != VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
                info->addressModeU != VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER) ||
            (info->addressModeV != VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
                info->addressModeV != VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER))))
        return false;
    return true;
}

static bool sampler_destroy_allocator_valid(bool explicit_allocator,
    const VkAllocationCallbacks *provided)
{
    return explicit_allocator ? provided && event_allocator_valid(provided) :
        provided == nullptr;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_sampler(VkDevice device,
    const VkSamplerCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkSampler *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    const VkDebugUtilsObjectNameInfoEXT *debug_name = nullptr;
    if (!device || !sampler_info_valid(device, info, &debug_name) ||
        !event_allocator_valid(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    // samplerAnisotropy is not supported and VK_KHR_sampler_mirror_clamp_to_edge
    // is not offered. A sampler is retained host state; no queue samples yet.
    if (info->anisotropyEnable ||
        info->addressModeU == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE ||
        info->addressModeV == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE ||
        info->addressModeW == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkAllocationCallbacks callbacks = effective_event_allocator(device, allocator);
    // An empty record selects the default host allocator.
    if (callbacks.pfnAllocation && !event_allocator_valid(&callbacks))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *sampler = allocate_vulkan_object<VkSampler_T>(callbacks.pfnAllocation ?
        &callbacks : nullptr, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!sampler) return VK_ERROR_OUT_OF_HOST_MEMORY;
    sampler->owner = device;
    sampler->allocator = callbacks;
    sampler->allocator_explicit = allocator != nullptr;
    sampler->create_info = *info;
    sampler->create_info.pNext = nullptr;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->sampler_count >= osvgpu_max_sampler_allocations) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        free_vulkan_object(sampler, callbacks);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    ++device->sampler_count;
    sampler->next = device->samplers;
    device->samplers = sampler;
    ReleaseSRWLockExclusive(&device->sync_lock);
    if (debug_name) {
        // A name chained to the create info names the new sampler, as
        // vkSetDebugUtilsObjectNameEXT would; its objectType and objectHandle
        // cannot refer to it yet. A name that cannot be stored is dropped and
        // does not fail the creation.
        const VkDebugUtilsObjectNameInfoEXT name{
            VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr,
            VK_OBJECT_TYPE_SAMPLER, debug_utils_handle_key(sampler), debug_name->pObjectName};
        static_cast<void>(set_debug_utils_object_name(device, &name));
    }
    *out = sampler;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_sampler(VkDevice device,
    VkSampler sampler, const VkAllocationCallbacks *allocator)
{
    if (!device || !sampler || !event_allocator_valid(allocator)) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->samplers;
    while (*link && *link != sampler) link = &(*link)->next;
    if (!*link || !sampler_destroy_allocator_valid((*link)->allocator_explicit,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    VkSampler found = *link;
    *link = found->next;
    --device->sampler_count;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_SAMPLER,
        debug_utils_handle_key(found));
    free_vulkan_object(found, found->allocator);
}

static bool shader_module_allocator_compatible(bool allocator_explicit,
    const VkAllocationCallbacks *provided)
{
    /* Cross-free behavior is the application's compatibility contract. Callback
     * wrapper identity and pUserData cannot establish whether two allocators
     * are compatible, so accept any complete custom record for custom-created
     * modules and retain the creation record for releasing owned storage. */
    return allocator_explicit ?
        provided && valid_shader_module_allocator(provided) : provided == nullptr;
}

static bool valid_shader_module_allocator(const VkAllocationCallbacks *allocator)
{
    return !allocator || (allocator->pfnAllocation && allocator->pfnReallocation &&
        allocator->pfnFree && (!!allocator->pfnInternalAllocation ==
            !!allocator->pfnInternalFree));
}

static VkShaderModule find_shader_module(VkDevice device, VkShaderModule module)
{
    for (VkShaderModule item = device ? device->shader_modules : nullptr;
         item; item = item->next)
        if (item == module) return item;
    return VK_NULL_HANDLE;
}

static VkPipeline find_pipeline(VkDevice device, VkPipeline pipeline)
{
    for (VkPipeline item = device ? device->pipelines : nullptr;
         item; item = item->next)
        if (item == pipeline) return item;
    return VK_NULL_HANDLE;
}

static bool pipeline_allocator_compatible(bool explicit_allocator,
    const VkAllocationCallbacks *provided)
{
    return explicit_allocator ? valid_pipeline_cache_allocator(provided) : provided == nullptr;
}

static HMODULE load_pipeline_compiler()
{
    static const WCHAR compiler_name[] = L"osvgpu-shader-compiler.dll";
    WCHAR path[32768]{};
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&load_pipeline_compiler), &owner))
        return nullptr;
    const DWORD length = GetModuleFileNameW(owner, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return nullptr;
    DWORD directory = 0;
    for (DWORD i = 0; i < length; ++i)
        if (path[i] == L'\\') directory = i + 1;
    if (!directory || directory + ARRAYSIZE(compiler_name) > ARRAYSIZE(path)) return nullptr;
    std::memcpy(path + directory, compiler_name, sizeof(compiler_name));
    return LoadLibraryExW(path, nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

// vulkan/pipeline_introspection.inc, included below.
static bool introspection_feature_struct(VkStructureType type);
static void read_introspection_feature(const VkBaseInStructure &node,
    osvgpu_introspection_device &requested);
static VkResult capture_compute_introspection(VkPipeline pipeline,
    VkPipelineCreateFlags flags, const VkPipelineLayout_T &layout,
    const osvgpu_spirv_request &request, const osvgpu_compiled_program &program);

static void release_pipeline(VkPipeline pipeline)
{
    if (!pipeline) return;
    for (auto *storage : pipeline->graphics_storage) {
        if (!storage) continue;
        auto *owner = pipeline->owner->transfer;
        if (storage->allocation && osvgpu_destroy_wddm_buffer(owner->backend.device,
                storage->allocation, transfer_calls()) != STATUS_SUCCESS) {
            defer_staging_destroy(owner, storage);
        } else {
            if (storage->backing) VirtualFree(storage->backing, 0, MEM_RELEASE);
            std::free(storage);
        }
    }
    if (pipeline->compiler_free && pipeline->program.code)
        pipeline->compiler_free(&pipeline->program);
    if (pipeline->compiler_module) FreeLibrary(pipeline->compiler_module);
    std::free(pipeline->general_compute);
    osvgpu_release_pipeline_introspection(pipeline->introspection, pipeline->allocator);
    free_vulkan_object(pipeline, pipeline->allocator);
}

#include "vulkan/compute_grid.inc"
#include "vulkan/compute_specialization.inc"

static bool compute_storage_layout(VkPipelineLayout layout)
{
    if (layout->set_layout_count != 1 || layout->push_constant_range_count ||
        layout->set_layouts[0].flags)
        return false;
    const auto &set = layout->set_layouts[0];
    if (set.binding_count < 2 || set.binding_count > 4)
        return false;
    for (uint32_t i = 0; i < set.binding_count; ++i) {
        const auto &b = set.bindings[i];
        if (b.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            b.descriptorCount != 1 || b.stageFlags != VK_SHADER_STAGE_COMPUTE_BIT)
            return false;
    }
    return true;
}

static int validate_compute_storage(VkPipelineLayout layout,
    const osvgpu_spirv_compute_profile &profile)
{
    const auto &set = layout->set_layouts[0];
    if (!profile.storage_count || profile.storage_count > set.binding_count ||
        !profile.access_count || profile.access_count > OSVGPU_SPIRV_COMPUTE_ACCESSES ||
        profile.reads_num_workgroups || profile.native.program.cb_mask != 1u)
        return OSVGPU_COMPILE_UNSUPPORTED;
    for (uint32_t i = 0; i < profile.storage_count; ++i) {
        const auto &binding = profile.storage[i];
        bool found = false;
        for (uint32_t j = 0; j < set.binding_count; ++j)
            found |= binding.binding == set.bindings[j].binding;
        if (binding.set || !found) return OSVGPU_COMPILE_UNSUPPORTED;
    }
    for (uint32_t i = 0; i < profile.access_count; ++i) {
        const auto &access = profile.accesses[i];
        if (access.slot >= profile.storage_count || access.stride || !access.bytes ||
            ((access.offset | access.bytes) & 3u))
            return OSVGPU_COMPILE_UNSUPPORTED;
    }
    return 0;
}

#include "vulkan/pipeline_feedback.inc"

[[maybe_unused]] static VKAPI_ATTR VkResult VKAPI_CALL create_compute_pipelines(VkDevice device,
    VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo *infos,
    const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    if (!device || (count && (!infos || !out)) ||
        !valid_pipeline_cache_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < count; ++i) out[i] = VK_NULL_HANDLE;
#ifndef OSVGPU_WDDM_FIXTURE
    if (!compute_enabled(device)) return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
    AcquireSRWLockShared(&device->sync_lock);
    const bool cache_valid = !cache || find_pipeline_cache(device, cache);
    ReleaseSRWLockShared(&device->sync_lock);
    if (!cache_valid) return VK_ERROR_INITIALIZATION_FAILED;
    if (device->pipeline_feedback_enabled)
        for (uint32_t i = 0; i < count; ++i) clear_pipeline_feedback(infos[i].pNext);
    VkResult first_error = VK_SUCCESS;
    bool compile_required = false;
    for (uint32_t i = 0; i < count; ++i) {
        const VkComputePipelineCreateInfo &info = infos[i];
        // A null earlier entry is a pipeline that was not created.
        if (i && !out[i - 1] &&
            osvgpu_pipeline_early_return(device->introspection, infos[i - 1].flags))
            break;
        const osvgpu_pipeline_feedback_scope feedback(device->pipeline_feedback_enabled,
            info.pNext);
        // Before anything else is read: with this flag a stage may name its
        // shader by identifier only, with no module.
        if (osvgpu_pipeline_compile_forbidden(device->introspection, info.flags)) {
            compile_required = true;
            continue;
        }
        // The base pipeline fields are not read: they mean nothing without
        // VK_PIPELINE_CREATE_DERIVATIVE_BIT, and with it they are a hint this
        // compiler does not use.
        const bool dispatch_base = (info.flags & VK_PIPELINE_CREATE_DISPATCH_BASE_BIT) != 0;
        if (info.sType != VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO ||
            !skip_create_info_chain(info.pNext) ||
            (dispatch_base && !compute_tiles_enabled(device) && !general_dispatch_base_enabled(device)) ||
            !osvgpu_pipeline_flags_supported(device->introspection,
                info.flags & ~VK_PIPELINE_CREATE_DISPATCH_BASE_BIT) ||
            info.stage.sType != VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO ||
            !validation_cache_chain(device, info.stage.pNext) || info.stage.flags ||
            info.stage.stage != VK_SHADER_STAGE_COMPUTE_BIT ||
            !info.stage.pName || !info.layout) {
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_FEATURE_NOT_PRESENT;
            continue;
        }
        size_t entry_bytes = std::strlen(info.stage.pName);
        // The application keeps these immutable inputs alive through creation.
        AcquireSRWLockShared(&device->sync_lock);
        VkShaderModule module = find_shader_module(device, info.stage.module);
        VkPipelineLayout layout = find_pipeline_layout(device, info.layout);
        ReleaseSRWLockShared(&device->sync_lock);
        if (!module || !layout || !entry_bytes || entry_bytes > 255 ||
            module->code_size / sizeof(uint32_t) > UINT32_MAX) {
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_INITIALIZATION_FAILED;
            continue;
        }
        if (!compute_specialization_supported(module->code,
                module->code_size / sizeof(uint32_t), info.stage.pSpecializationInfo)) {
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_FEATURE_NOT_PRESENT;
            continue;
        }
        /* The current compiler profile accepts exactly set 0/binding 0 as a
         * storage buffer. Do not create a pipeline for a layout the runtime
         * could not bind, even though dispatch remains unavailable. */
        bool storage_binding = false;
        if (layout->set_layout_count) {
            const auto &set0 = layout->set_layouts[0];
            for (uint32_t b = 0; b < set0.binding_count; ++b) {
                const auto &binding = set0.bindings[b];
                if (binding.binding == 0 && binding.descriptorCount == 1 &&
                    binding.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
                    (binding.stageFlags & VK_SHADER_STAGE_COMPUTE_BIT))
                    storage_binding = true;
            }
        }
        bool image_layout = compute_enabled(device) &&

            (device->transfer->backend.spirv_compute_storage_image ||
             device->transfer->backend.spirv_compute_image_atomics) && layout->set_layout_count == 1 &&
            !layout->push_constant_range_count && !layout->set_layouts[0].flags &&
            layout->set_layouts[0].binding_count &&
            layout->set_layouts[0].binding_count <= OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS;
        if (image_layout) {
            const auto &set = layout->set_layouts[0];
            for (uint32_t b = 0; b < set.binding_count; ++b) {
                const auto &binding = set.bindings[b];
                image_layout &= binding.descriptorCount == 1 &&
                    binding.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE &&
                    binding.stageFlags == VK_SHADER_STAGE_COMPUTE_BIT;
            }
        }
        const bool multi_storage = OSVGPU_INTERNAL_VULKAN_COMPUTE_STORAGE && compute_enabled(device) &&
            device->transfer->backend.isolated_general_compute && compute_storage_layout(layout);
        if (!image_layout && !multi_storage && (!storage_binding || (compute_enabled(device) &&
            (layout->set_layout_count != 1 ||
             (layout->set_layouts[0].flags &
                ~VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) ||
             layout->set_layouts[0].binding_count != 1 ||
             layout->set_layouts[0].bindings[0].stageFlags != VK_SHADER_STAGE_COMPUTE_BIT ||
             layout->push_constant_range_count)))) {
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_FEATURE_NOT_PRESENT;
            continue;
        }
        HMODULE compiler = load_pipeline_compiler();
        if (!compiler) {
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_INITIALIZATION_FAILED;
            continue;
        }
        FARPROC compile_proc = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_compute");
        FARPROC free_proc = GetProcAddress(compiler, "osvgpu_compiler_free");
        osvgpu_compiler_free_fn compiler_free = nullptr;
        int (*compile_compute)(const osvgpu_spirv_request *, osvgpu_spirv_compute *,
            char *, uint32_t) = nullptr;
        std::memcpy(&compile_compute, &compile_proc, sizeof(compile_compute));
        std::memcpy(&compiler_free, &free_proc, sizeof(compiler_free));
        if (!compile_compute || !compiler_free) {
            FreeLibrary(compiler);
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_INITIALIZATION_FAILED;
            continue;
        }
        osvgpu_spirv_compute compiled{};
        compiled.program.size = sizeof(compiled.program);
        compiled.program.abi = OSVGPU_COMPILER_ABI;
        const osvgpu_spirv_request request{
            sizeof(request), OSVGPU_SPIRV_ABI, OSVGPU_SPIRV_COMPUTE, 89,
            static_cast<uint32_t>(module->code_size / sizeof(uint32_t)),
            static_cast<uint32_t>(entry_bytes), module->code, info.stage.pName,
        };
        char error[256]{};
        int status = compile_compute(&request, &compiled, error, sizeof(error));
        bool grid = false, static_store = false, tiled = false;
        osvgpu_spirv_compute_profile general{};
        const bool admit_static_store = compute_enabled(device) &&
            device->transfer->backend.spirv_compute_static_store;
        const bool general_base = dispatch_base && general_dispatch_base_enabled(device);
        if (!multi_storage && !image_layout && !general_base && compute_tiles_enabled(device) && status != OSVGPU_COMPILE_NOMEM &&
            (status || !osvgpu_wddm_compute_store_matches(&compiled))) {
            if (compiled.program.code) compiler_free(&compiled.program);
            compiled = {};
            const bool subgroup = osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
                device->transfer->backend.spirv_compute_subgroup;
            status = compile_wddm_compute_tile(compiler, request, compiled, error, subgroup);
            tiled = status == 0;
        }
        if (!multi_storage && !image_layout && !general_base && !tiled && (compute_grid_enabled(device) || admit_static_store) &&
            status != OSVGPU_COMPILE_NOMEM && (status ||
            !osvgpu_wddm_compute_store_matches(&compiled))) {
            if (compiled.program.code) compiler_free(&compiled.program);
            compiled = {};
            status = compile_wddm_compute_profile(compiler, request, compiled, error,
                compute_grid_enabled(device), admit_static_store, grid, static_store);
        }
        // Command 47 from Vulkan: storage-image layouts, general DispatchBase, and shaders the
        // pinned profiles do not take, when the isolated general path is available (features3 bit 3).
        if (!tiled && !grid && !static_store && (!dispatch_base || general_base) &&
            status != OSVGPU_COMPILE_NOMEM && compute_enabled(device) &&
            (multi_storage || image_layout || general_base ||
             (device->transfer->backend.isolated_general_compute &&
              (status || !osvgpu_wddm_compute_store_matches(&compiled))))) {
            if (compiled.program.code) compiler_free(&compiled.program);
            compiled = {};
            FARPROC profile_proc = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_compute_profile");
            decltype(&osvgpu_compiler_compile_spirv_compute_profile) profile = nullptr;
            std::memcpy(&profile, &profile_proc, sizeof(profile));
            general.size = sizeof(general);
            general.abi = image_layout ? OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI :
                OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI;
            general.native.program.size = sizeof(general.native.program);
            general.native.program.abi = OSVGPU_COMPILER_ABI;
            status = profile ? profile(&request, &general, error, sizeof(error)) : OSVGPU_COMPILE_UNSUPPORTED;
            compiled = general.native;
            if (!status && image_layout) {
                const auto &set = layout->set_layouts[0];
                if (!general.storage_count) status = OSVGPU_COMPILE_UNSUPPORTED;
                for (uint32_t index = 0; !status && index < general.storage_count; ++index) {
                    bool found = false;
                    for (uint32_t b = 0; b < set.binding_count; ++b)
                        found |= !general.storage[index].set &&
                            general.storage[index].binding == set.bindings[b].binding;
                    if (!found) status = OSVGPU_COMPILE_UNSUPPORTED;
                }

                const auto &backend = device->transfer->backend;
                for (uint32_t access = 0; !status && access < general.access_count; ++access) {
                    const auto &record = general.accesses[access];
                    const bool atomic_format = backend.spirv_compute_image_atomics &&
                        (record.bytes == 24 || record.bytes == 33);
                    if (!(record.access & OSVGPU_SPIRV_COMPUTE_IMAGE) ||
                        (!backend.spirv_compute_storage_image && !atomic_format) ||
                        ((record.access & OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC) && !atomic_format))
                        status = OSVGPU_COMPILE_UNSUPPORTED;
                }
            }
            if (!status && multi_storage)
                status = validate_compute_storage(layout, general);
            if (!status && !image_layout && !multi_storage && (general.storage_count != 1 ||
                    general.storage[0].set || general.storage[0].binding))
                status = OSVGPU_COMPILE_UNSUPPORTED;
            for (const auto &constant : general.constants.slot)
                if (!status && constant.bytes) status = OSVGPU_COMPILE_UNSUPPORTED;
        }
        if ((dispatch_base && !tiled && !general.abi) || status != 0 ||
            !compiled.program.code || !compiled.program.code_bytes) {
            if (compiled.program.code) compiler_free(&compiled.program);
            std::fprintf(stderr, "osvgpu compute: compiler status=%d %s\n", status, error);
            FreeLibrary(compiler);
            const VkResult result = status == OSVGPU_COMPILE_NOMEM ? VK_ERROR_OUT_OF_HOST_MEMORY :
                status == OSVGPU_COMPILE_INVALID ? VK_ERROR_INVALID_SHADER_NV : VK_ERROR_FEATURE_NOT_PRESENT;
            if (first_error == VK_SUCCESS) first_error = result;
            continue;
        }
        const VkAllocationCallbacks effective = effective_pipeline_cache_allocator(device, allocator);
        const VkAllocationCallbacks *object_allocator = effective.pfnAllocation ? &effective : nullptr;
        auto *pipeline = allocate_vulkan_object<VkPipeline_T>(object_allocator,
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
        if (!pipeline) {
            compiler_free(&compiled.program);
            FreeLibrary(compiler);
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            continue;
        }
        pipeline->owner = device;
        pipeline->allocator = effective;
        pipeline->has_explicit_allocator = allocator != nullptr;
        pipeline->compiler_module = compiler;
        pipeline->compiler_free = compiler_free;
        pipeline->program = compiled.program;
        pipeline->push_descriptor_layout = (layout->set_layouts[0].flags &
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) != 0;
        pipeline->compute_grid = grid;
        pipeline->compute_tiled = tiled;
        pipeline->compute_dispatch_base = dispatch_base;
        pipeline->compute_storage_offset = compiled.storage_offset;
        if (general.abi) {
            std::memcpy(pipeline->compute_local, compiled.local_size, sizeof(pipeline->compute_local));
            pipeline->compute_shared_bytes = compiled.shared_bytes;
            pipeline->compute_barriers = compiled.control_barriers;

            if (image_layout) {
                pipeline->compute_image_count = general.storage_count;
                for (uint32_t index = 0; index < general.storage_count; ++index)
                    pipeline->compute_images[index].binding = general.storage[index].binding;
            }
            for (uint32_t access = 0; access < general.access_count; ++access) {
                const auto &record = general.accesses[access];
                if (image_layout) {
                    pipeline->compute_images[record.slot].access |= record.access |
                        (record.bytes << OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT);
                } else {
                    pipeline->compute_access |= record.access;
                }
            }
        }
        if (multi_storage) {
            pipeline->general_compute = static_cast<osvgpu_spirv_compute_profile *>(
                std::malloc(sizeof(general)));
            if (!pipeline->general_compute) {
                release_pipeline(pipeline);
                if (first_error == VK_SUCCESS) first_error = VK_ERROR_OUT_OF_HOST_MEMORY;
                continue;
            }
            *pipeline->general_compute = general;
        }
        const VkResult captured = capture_compute_introspection(pipeline, info.flags,
            *layout, request, compiled.program);
        if (captured != VK_SUCCESS) {
            release_pipeline(pipeline);
            if (first_error == VK_SUCCESS) first_error = captured;
            continue;
        }
        if (compute_enabled(device)) {
            if (!general.abi && !tiled && !grid && !static_store && !osvgpu_wddm_compute_store_matches(&compiled)) {
                std::fprintf(stderr, "osvgpu compute: unsupported image (%u bytes, %u GPRs)\n",
                    compiled.program.code_bytes, compiled.program.gprs);
                release_pipeline(pipeline);
                if (first_error == VK_SUCCESS) first_error = VK_ERROR_FEATURE_NOT_PRESENT;
                continue;
            }
            auto *storage = static_cast<osvgpu_pending_staging *>(std::calloc(1, sizeof(osvgpu_pending_staging)));
            pipeline->graphics_storage[0] = storage;
            NTSTATUS upload = STATUS_NO_MEMORY;
            if (storage) {
                storage->backing = VirtualAlloc(nullptr, osvgpu_page_bytes,
                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                if (storage->backing) {
                    std::memcpy(storage->backing, compiled.program.code, compiled.program.code_bytes);
                    bool owned = false;
                    upload = osvgpu_create_wddm_buffer(device->transfer->backend.device,
                        storage->backing, osvgpu_page_bytes, storage->allocation, owned, transfer_calls());
                }
            }
            std::fprintf(stderr, "osvgpu compute: upload NTSTATUS=0x%08lx\n",
                static_cast<unsigned long>(upload));
            if (upload != STATUS_SUCCESS) {
                release_pipeline(pipeline);
                if (first_error == VK_SUCCESS) first_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                continue;
            }
        }
        AcquireSRWLockExclusive(&device->sync_lock);
        pipeline->next = device->pipelines;
        device->pipelines = pipeline;
        ReleaseSRWLockExclusive(&device->sync_lock);
        VkValidationCacheEXT stage_cache = VK_NULL_HANDLE;
        if (validation_cache_chain(device, info.stage.pNext, &stage_cache))
            validation_cache_note(stage_cache, request.code, size_t(request.dwords) * 4);
        out[i] = pipeline;
    }
    if (first_error != VK_SUCCESS) return first_error;
    return compile_required ? VK_PIPELINE_COMPILE_REQUIRED : VK_SUCCESS;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL destroy_pipeline(VkDevice device, VkPipeline pipeline,
    const VkAllocationCallbacks *allocator)
{
    if (!device || !pipeline) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkPipeline found = find_pipeline(device, pipeline);
    if (!found || !pipeline_allocator_compatible(found->has_explicit_allocator, allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    if (found->recording_refs) {
        found->destroy_requested = true;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->pipelines;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_PIPELINE,
        debug_utils_handle_key(found));
    release_pipeline(found);
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" bool osvgpu_vulkan_fixture_compute_pipeline(const uint32_t *code,
    size_t code_bytes)
{
    if (!code || code_bytes < 20 || (code_bytes & 3u)) return false;
    VkDevice_T device{};
    InitializeSRWLock(&device.sync_lock);
    VkShaderModuleCreateInfo shader_info{};
    shader_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shader_info.codeSize = code_bytes;
    shader_info.pCode = code;
    VkShaderModule module = VK_NULL_HANDLE;
    if (create_shader_module(&device, &shader_info, nullptr, &module) != VK_SUCCESS)
        return false;
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    osvgpu_pipeline_set_layout set{};
    set.binding_count = 1;
    set.bindings = &binding;
    VkPipelineLayout_T layout{};
    layout.owner = &device;
    layout.set_layout_count = 1;
    layout.set_layouts = &set;
    device.pipeline_layouts = &layout;
    VkComputePipelineCreateInfo good{};
    good.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    good.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    good.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    good.stage.module = module;
    good.stage.pName = "writeResult";
    good.layout = &layout;
    good.basePipelineIndex = -1;
    VkPipeline pipelines[3]{};
    VkPipeline first_pipeline = VK_NULL_HANDLE;
    VkPipeline third_pipeline = VK_NULL_HANDLE;
    VkComputePipelineCreateInfo batch[3] = {good, good, good};
    batch[1].flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    const VkResult partial = create_compute_pipelines(&device, VK_NULL_HANDLE, 3,
        batch, nullptr, pipelines);
    first_pipeline = pipelines[0];
    third_pipeline = pipelines[2];
    pipelines[0] = pipelines[2] = VK_NULL_HANDLE;
    if (partial != VK_ERROR_FEATURE_NOT_PRESENT || !first_pipeline || pipelines[1] ||
        !third_pipeline) goto fail;
    {
        const VkSpecializationInfo empty_specialization{};
        VkValidationFeaturesEXT validation{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
            nullptr, 0, nullptr, 0, nullptr};
        batch[0] = good;
        batch[0].pNext = &validation;
        batch[0].stage.pNext = &validation;
        // Without VK_PIPELINE_CREATE_DERIVATIVE_BIT both are ignored.
        batch[0].stage.pSpecializationInfo = &empty_specialization;
        batch[0].basePipelineHandle = first_pipeline;
        batch[0].basePipelineIndex = 0;
        if (create_compute_pipelines(&device, VK_NULL_HANDLE, 1, batch, nullptr,
                pipelines) != VK_SUCCESS || !pipelines[0]) goto fail;
        destroy_pipeline(&device, pipelines[0], nullptr);
        pipelines[0] = VK_NULL_HANDLE;

        // The actual pinned program has no SpecId decorations.
        const VkSpecializationMapEntry unused{0, 0, sizeof(uint32_t)};
        const uint32_t value = 1;
        const VkSpecializationInfo nonempty{1, &unused, sizeof(value), &value};
        batch[0].stage.pSpecializationInfo = &nonempty;
        if (create_compute_pipelines(&device, VK_NULL_HANDLE, 1, batch, nullptr,
                pipelines) != VK_SUCCESS || !pipelines[0]) goto fail;
        destroy_pipeline(&device, pipelines[0], nullptr);
        pipelines[0] = VK_NULL_HANDLE;

        // An OpDecorate SpecId 0 makes ID 0 relevant to the compiler interface.
        const uint32_t declared[] = {0x07230203, 0x00010000, 0, 2, 0,
            (4u << 16) | 71u, 1, 1, 0};
        if (compute_specialization_supported(declared, sizeof(declared) / sizeof(declared[0]),
                &nonempty)) goto fail;

        batch[0].stage.pSpecializationInfo = &nonempty;
        validation.pNext = &validation;
        VkAllocationCallbacks forbidden_allocations{};
        bool allocation_requested = false;
        forbidden_allocations.pUserData = &allocation_requested;
        forbidden_allocations.pfnAllocation = [](void *user, size_t, size_t,
                VkSystemAllocationScope) -> void * {
            *static_cast<bool *>(user) = true;
            return nullptr;
        };
        forbidden_allocations.pfnReallocation = [](void *, void *, size_t, size_t,
                VkSystemAllocationScope) -> void * { return nullptr; };
        forbidden_allocations.pfnFree = [](void *, void *) {};
        for (unsigned stage = 0; stage < 2; ++stage) {
            batch[0].pNext = stage ? nullptr : &validation;
            batch[0].stage.pNext = stage ? &validation : nullptr;
            if (create_compute_pipelines(&device, VK_NULL_HANDLE, 1, batch,
                    &forbidden_allocations, pipelines) != VK_ERROR_FEATURE_NOT_PRESENT ||
                pipelines[0] || allocation_requested) goto fail;
        }
    }
    {
        VkAllocationCallbacks fail_allocation{};
        fail_allocation.pfnAllocation = [](void *, size_t, size_t,
                VkSystemAllocationScope) -> void * { return nullptr; };
        fail_allocation.pfnReallocation = [](void *, void *, size_t, size_t,
                VkSystemAllocationScope) -> void * { return nullptr; };
        fail_allocation.pfnFree = [](void *, void *) {};
        batch[0] = good;
        if (create_compute_pipelines(&device, VK_NULL_HANDLE, 1, batch,
                &fail_allocation, pipelines) != VK_ERROR_OUT_OF_HOST_MEMORY || pipelines[0])
            goto fail;
    }
    if (!first_pipeline || !third_pipeline || !first_pipeline->program.code ||
        !third_pipeline->program.code) goto fail;
    destroy_shader_module(&device, module, nullptr);
    module = VK_NULL_HANDLE;
    if (device.shader_modules || !first_pipeline->program.code ||
        !third_pipeline->program.code) goto fail;
    if (!fixture_compute_recording(&device, first_pipeline)) goto fail;
    first_pipeline = VK_NULL_HANDLE;
    destroy_pipeline(&device, first_pipeline, nullptr);
    destroy_pipeline(&device, third_pipeline, nullptr);
    first_pipeline = third_pipeline = VK_NULL_HANDLE;
    return true;
fail:
    for (auto pipeline : pipelines)
        if (pipeline) destroy_pipeline(&device, pipeline, nullptr);
    if (first_pipeline) destroy_pipeline(&device, first_pipeline, nullptr);
    if (third_pipeline) destroy_pipeline(&device, third_pipeline, nullptr);
    if (module) destroy_shader_module(&device, module, nullptr);
    return false;
}
#endif

static bool spirv_declares_draw_parameters(const uint32_t *words, size_t count)
{
    constexpr uint32_t spirv_magic = 0x07230203;
    constexpr uint32_t op_capability = (2u << 16) | 17u;
    constexpr uint32_t draw_parameters = 4427;
    if (count < 5 || words[0] != spirv_magic) return false;
    // SPIR-V capabilities are contiguous and precede all other instructions.
    for (size_t at = 5; count - at >= 2 && words[at] == op_capability; at += 2)
        if (words[at + 1] == draw_parameters) return true;
    return false;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_shader_module(VkDevice device,
    const VkShaderModuleCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkShaderModule *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO ||
        !skip_create_info_chain(info->pNext) || info->flags || !info->codeSize || (info->codeSize & 3u) ||
        !info->pCode || !valid_shader_module_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    VkValidationCacheEXT validation_cache = VK_NULL_HANDLE;
    if (!validation_cache_chain(device, info->pNext, &validation_cache))
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkAllocationCallbacks *effective_allocator = allocator;
    if (!effective_allocator && device->allocator.pfnAllocation)
        effective_allocator = &device->allocator;
    if (!effective_allocator && device->physical && device->physical->instance &&
        device->physical->instance->allocator.pfnAllocation)
        effective_allocator = &device->physical->instance->allocator;
    if (!valid_shader_module_allocator(effective_allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *module = allocate_vulkan_object<VkShaderModule_T>(effective_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!module) return VK_ERROR_OUT_OF_HOST_MEMORY;
    void *code = effective_allocator
        ? effective_allocator->pfnAllocation(effective_allocator->pUserData, info->codeSize,
            alignof(uint32_t), VK_SYSTEM_ALLOCATION_SCOPE_OBJECT)
        : std::malloc(info->codeSize);
    if (!code) {
        free_vulkan_object(module, effective_allocator ? *effective_allocator : VkAllocationCallbacks{});
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    std::memcpy(code, info->pCode, info->codeSize);
    module->owner = device;
    module->code = static_cast<uint32_t *>(code);
    module->code_size = info->codeSize;
    module->declares_draw_parameters = spirv_declares_draw_parameters(module->code,
        module->code_size / sizeof(uint32_t));
    module->allocator_explicit = allocator != nullptr;
    if (effective_allocator) module->allocator = *effective_allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    module->next = device->shader_modules;
    device->shader_modules = module;
    ReleaseSRWLockExclusive(&device->sync_lock);
    validation_cache_note(validation_cache, info->pCode, info->codeSize);
    *out = module;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_shader_module(VkDevice device,
    VkShaderModule module, const VkAllocationCallbacks *allocator)
{
    if (!device || !module) return;
    if (!valid_shader_module_allocator(allocator)) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->shader_modules;
    while (*link && *link != module) link = &(*link)->next;
    if (!*link || !shader_module_allocator_compatible((*link)->allocator_explicit, allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    VkShaderModule found = *link;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_SHADER_MODULE,
        debug_utils_handle_key(found));
    const VkAllocationCallbacks callbacks = found->allocator;
    if (callbacks.pfnFree) callbacks.pfnFree(callbacks.pUserData, found->code);
    else std::free(found->code);
    free_vulkan_object(found, callbacks);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_event(VkDevice device,
    const VkEventCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkEvent *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_EVENT_CREATE_INFO ||
        !skip_create_info_chain(info->pNext) ||
        // synchronization2 adds the device-only event, which the host may not
        // set, reset or query. This driver needs no other treatment for it.
        (info->flags & ~(device->synchronization2_enabled ?
            static_cast<VkEventCreateFlags>(VK_EVENT_CREATE_DEVICE_ONLY_BIT) : 0u)) ||
        !event_allocator_valid(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkAllocationCallbacks effective_allocator =
        effective_event_allocator(device, allocator);
    const VkAllocationCallbacks *event_allocator = effective_allocator.pfnAllocation
        ? &effective_allocator : nullptr;
    auto *event = allocate_vulkan_object<VkEvent_T>(event_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!event) return VK_ERROR_OUT_OF_HOST_MEMORY;
    event->owner = device;
    event->signaled = false;
    event->allocator = effective_allocator;
    event->has_explicit_allocator = allocator != nullptr;
    AcquireSRWLockExclusive(&device->sync_lock);
    event->next = device->events;
    device->events = event;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = event;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_event(VkDevice device, VkEvent event,
    const VkAllocationCallbacks *allocator)
{
    if (!device || !event) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkEvent found = find_event(device, event);
    if (!found || !event_destroy_allocator_valid(found->has_explicit_allocator,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    if (found->pending_uses) {
        found->destroy_requested = true;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->events;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_EVENT,
        debug_utils_handle_key(found));
    release_dependency2(found->dependency2);
    free_vulkan_object(found, found->allocator);
}

static void retry_device_event_destroys(VkDevice device)
{
    VkEvent retired = VK_NULL_HANDLE;
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->events;
    while (*link) {
        VkEvent event = *link;
        if (!event->destroy_requested || event->pending_uses) {
            link = &event->next;
            continue;
        }
        *link = event->next;
        event->next = retired;
        retired = event;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (retired) {
        VkEvent event = retired;
        retired = event->next;
        event->next = VK_NULL_HANDLE;
        debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_EVENT,
            debug_utils_handle_key(event));
#ifdef OSVGPU_WDDM_FIXTURE
        release_dependency2(event->dependency2);
#endif
        free_vulkan_object(event, event->allocator);
    }
}

static VkPipelineCache find_pipeline_cache(VkDevice device, VkPipelineCache cache)
{
    for (VkPipelineCache item = device ? device->pipeline_caches : VK_NULL_HANDLE;
         item; item = item->next)
        if (item == cache) return item;
    return VK_NULL_HANDLE;
}

static VkAllocationCallbacks effective_pipeline_cache_allocator(VkDevice device,
    const VkAllocationCallbacks *allocator)
{
    if (allocator) return *allocator;
    if (device->allocator.pfnAllocation) return device->allocator;
    if (device->physical && device->physical->instance)
        return device->physical->instance->allocator;
    return {};
}

static bool valid_pipeline_cache_allocator(const VkAllocationCallbacks *allocator)
{
    return !allocator || (allocator->pfnAllocation && allocator->pfnReallocation &&
        allocator->pfnFree &&
        (!!allocator->pfnInternalAllocation == !!allocator->pfnInternalFree));
}

static void *allocate_pipeline_cache_bytes(const VkAllocationCallbacks &allocator,
    size_t bytes)
{
    if (allocator.pfnAllocation)
        return allocator.pfnAllocation(allocator.pUserData, bytes,
            alignof(uint32_t), VK_SYSTEM_ALLOCATION_SCOPE_CACHE);
    return std::malloc(bytes);
}

static void free_pipeline_cache_bytes(const VkAllocationCallbacks &allocator,
    void *bytes)
{
    if (!bytes) return;
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, bytes);
    else std::free(bytes);
}

static void write_pipeline_cache_header(VkDevice device, uint8_t *data)
{
    VkPhysicalDeviceProperties properties{};
    get_properties(device->physical, &properties);
    VkPipelineCacheHeaderVersionOne header{};
    header.headerSize = sizeof(header);
    header.headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
    header.vendorID = properties.vendorID;
    header.deviceID = properties.deviceID;
    std::memcpy(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE);
    // Pipeline cache header fields are serialized little-endian. This x64 ICD
    // runs on little-endian Windows, and the header layout is statically checked.
    std::memcpy(data, &header, sizeof(header));
}

static bool pipeline_cache_data_compatible(VkDevice device, const void *data,
    size_t size)
{
    if (!data || size < sizeof(VkPipelineCacheHeaderVersionOne)) return false;
    VkPipelineCacheHeaderVersionOne header{};
    std::memcpy(&header, data, sizeof(header));
    if (header.headerSize != sizeof(header) ||
        header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
        return false;
    VkPhysicalDeviceProperties properties{};
    get_properties(device->physical, &properties);
    return header.vendorID == properties.vendorID &&
        header.deviceID == properties.deviceID &&
        !std::memcmp(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE);
}

static bool bytes_contain(const uint8_t *haystack, size_t haystack_size,
    const uint8_t *needle, size_t needle_size)
{
    if (!needle_size) return true;
    if (needle_size > haystack_size) return false;
    for (size_t offset = 0; offset <= haystack_size - needle_size; ++offset)
        if (!std::memcmp(haystack + offset, needle, needle_size)) return true;
    return false;
}

#ifdef OSVGPU_WDDM_FIXTURE
static VkResult append_pipeline_cache_payload(VkDevice device, VkPipelineCache cache,
    const void *payload, size_t payload_size)
{
    if (!device || !cache || (!payload && payload_size))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (!payload_size) return VK_SUCCESS;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkPipelineCache found = find_pipeline_cache(device, cache);
    if (!found) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (payload_size > SIZE_MAX - found->data_size) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const size_t new_size = found->data_size + payload_size;
    auto *data = static_cast<uint8_t *>(allocate_pipeline_cache_bytes(
        found->allocator, new_size));
    if (!data) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    std::memcpy(data, found->data, found->data_size);
    std::memcpy(data + found->data_size, payload, payload_size);
    const VkAllocationCallbacks allocator = found->allocator;
    uint8_t *old_data = found->data;
    found->data = data;
    found->data_size = new_size;
    ReleaseSRWLockExclusive(&device->sync_lock);
    free_pipeline_cache_bytes(allocator, old_data);
    return VK_SUCCESS;
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL create_pipeline_cache(VkDevice device,
    const VkPipelineCacheCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkPipelineCache *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    // Cache access is always serialized on sync_lock, so the externally
    // synchronized flag changes nothing.
    const VkPipelineCacheCreateFlags allowed_flags = device &&
        device->introspection.cache_control_feature ?
        VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT : 0;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO ||
        !skip_create_info_chain(info->pNext) || (info->flags & ~allowed_flags) ||
        !valid_pipeline_cache_allocator(allocator) ||
        (info->initialDataSize && !info->pInitialData))
        return VK_ERROR_INITIALIZATION_FAILED;
    const bool compatible = info->initialDataSize &&
        pipeline_cache_data_compatible(device, info->pInitialData, info->initialDataSize);
    const size_t data_size = compatible ? info->initialDataSize :
        sizeof(VkPipelineCacheHeaderVersionOne);
    const VkAllocationCallbacks effective_allocator =
        effective_pipeline_cache_allocator(device, allocator);
    const VkAllocationCallbacks *cache_allocator = effective_allocator.pfnAllocation
        ? &effective_allocator : nullptr;
    auto *cache = allocate_vulkan_object<VkPipelineCache_T>(cache_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_CACHE);
    if (!cache) return VK_ERROR_OUT_OF_HOST_MEMORY;
    cache->allocator = effective_allocator;
    cache->has_explicit_allocator = allocator != nullptr;
    cache->data = static_cast<uint8_t *>(allocate_pipeline_cache_bytes(
        cache->allocator, data_size));
    if (!cache->data) {
        free_vulkan_object(cache, cache->allocator);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    cache->data_size = data_size;
    if (compatible) std::memcpy(cache->data, info->pInitialData, data_size);
    else write_pipeline_cache_header(device, cache->data);
    cache->owner = device;
    AcquireSRWLockExclusive(&device->sync_lock);
    cache->next = device->pipeline_caches;
    device->pipeline_caches = cache;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = cache;
    return VK_SUCCESS;
}

static bool pipeline_cache_allocator_compatible(const VkPipelineCache cache,
    const VkAllocationCallbacks *provided)
{
    // Cross-free compatibility is an application contract. Function pointer
    // identity cannot establish it because callers may use distinct wrappers.
    return cache->has_explicit_allocator ? valid_pipeline_cache_allocator(provided) :
        provided == nullptr;
}

static VKAPI_ATTR void VKAPI_CALL destroy_pipeline_cache(VkDevice device,
    VkPipelineCache cache, const VkAllocationCallbacks *allocator)
{
    if (!device || !cache) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkPipelineCache found = find_pipeline_cache(device, cache);
    if (!found || !pipeline_cache_allocator_compatible(found, allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->pipeline_caches;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    found->owner = nullptr;
    const VkAllocationCallbacks free_allocator = found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_PIPELINE_CACHE,
        debug_utils_handle_key(found));
    free_pipeline_cache_bytes(free_allocator, found->data);
    free_vulkan_object(found, free_allocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_pipeline_cache_data(VkDevice device,
    VkPipelineCache cache, size_t *data_size, void *data)
{
    if (!device || !cache || !data_size) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockShared(&device->sync_lock);
    VkPipelineCache found = find_pipeline_cache(device, cache);
    if (!found) {
        ReleaseSRWLockShared(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (!data) {
        *data_size = found->data_size;
        ReleaseSRWLockShared(&device->sync_lock);
        return VK_SUCCESS;
    }
    const size_t capacity = *data_size;
    if (capacity < sizeof(VkPipelineCacheHeaderVersionOne)) {
        *data_size = 0;
        ReleaseSRWLockShared(&device->sync_lock);
        return VK_INCOMPLETE;
    }
    const size_t written = capacity < found->data_size ? capacity : found->data_size;
    std::memcpy(data, found->data, written);
    *data_size = written;
    const bool incomplete = written < found->data_size;
    ReleaseSRWLockShared(&device->sync_lock);
    return incomplete ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL merge_pipeline_caches(VkDevice device,
    VkPipelineCache destination, uint32_t source_count,
    const VkPipelineCache *sources)
{
    if (!device || !destination || !source_count || !sources)
        return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkPipelineCache dst = find_pipeline_cache(device, destination);
    if (!dst) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const uint8_t *dst_payload = dst->data + sizeof(VkPipelineCacheHeaderVersionOne);
    size_t dst_payload_size = dst->data_size - sizeof(VkPipelineCacheHeaderVersionOne);
    size_t addition = 0;
    for (uint32_t i = 0; i < source_count; ++i) {
        VkPipelineCache source = find_pipeline_cache(device, sources[i]);
        if (!source || source == dst) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const uint8_t *payload = source->data + sizeof(VkPipelineCacheHeaderVersionOne);
        const size_t payload_size = source->data_size - sizeof(VkPipelineCacheHeaderVersionOne);
        if (!payload_size || bytes_contain(dst_payload, dst_payload_size, payload, payload_size))
            continue;
        bool seen = false;
        for (uint32_t j = 0; j < i; ++j) {
            VkPipelineCache previous = find_pipeline_cache(device, sources[j]);
            if (!previous) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            const uint8_t *previous_payload = previous->data +
                sizeof(VkPipelineCacheHeaderVersionOne);
            const size_t previous_size = previous->data_size -
                sizeof(VkPipelineCacheHeaderVersionOne);
            if (bytes_contain(previous_payload, previous_size, payload, payload_size)) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            if (payload_size > SIZE_MAX - addition) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            addition += payload_size;
        }
    }
    if (!addition) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_SUCCESS;
    }
    if (addition > SIZE_MAX - dst->data_size) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const size_t merged_size = dst->data_size + addition;
    auto *merged = static_cast<uint8_t *>(allocate_pipeline_cache_bytes(
        dst->allocator, merged_size));
    if (!merged) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    std::memcpy(merged, dst->data, dst->data_size);
    size_t merged_payload_size = dst_payload_size;
    for (uint32_t i = 0; i < source_count; ++i) {
        VkPipelineCache source = find_pipeline_cache(device, sources[i]);
        const uint8_t *payload = source->data + sizeof(VkPipelineCacheHeaderVersionOne);
        const size_t payload_size = source->data_size -
            sizeof(VkPipelineCacheHeaderVersionOne);
        if (payload_size && !bytes_contain(merged + sizeof(VkPipelineCacheHeaderVersionOne),
                merged_payload_size, payload, payload_size)) {
            std::memcpy(merged + dst->data_size + (merged_payload_size - dst_payload_size),
                payload, payload_size);
            merged_payload_size += payload_size;
        }
    }
    const size_t actual_merged_size = sizeof(VkPipelineCacheHeaderVersionOne) +
        merged_payload_size;
    uint8_t *old_data = dst->data;
    dst->data = merged;
    dst->data_size = actual_merged_size;
    ReleaseSRWLockExclusive(&device->sync_lock);
    free_pipeline_cache_bytes(dst->allocator, old_data);
    return VK_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" ICD_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
osvgpu_vulkan_fixture_append_pipeline_cache_payload(VkDevice device,
    VkPipelineCache cache, const void *payload, size_t payload_size)
{
    return append_pipeline_cache_payload(device, cache, payload, payload_size);
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL get_event_status(VkDevice device, VkEvent event)
{
    if (!device || !event) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockShared(&device->sync_lock);
    VkEvent found = find_event(device, event);
    const VkResult status = !found ? VK_ERROR_INITIALIZATION_FAILED :
        device->lost ? VK_ERROR_DEVICE_LOST :
        found->signaled ? VK_EVENT_SET : VK_EVENT_RESET;
    ReleaseSRWLockShared(&device->sync_lock);
    return status;
}

static VKAPI_ATTR VkResult VKAPI_CALL set_event(VkDevice device, VkEvent event)
{
    if (!device || !event) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkEvent found = find_event(device, event);
    if (found) {
        // Retires nothing: only an unsignaled event changes, and it holds none.
        change_event_signal(found, true, osvgpu_event_signal::host, nullptr);
        WakeAllConditionVariable(&device->sync_changed);
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return found ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_event(VkDevice device, VkEvent event)
{
    if (!device || !event) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkEvent found = find_event(device, event);
    osvgpu_dependency2 *const retired = found ? change_event_signal(found, false,
        osvgpu_event_signal::host, nullptr) : nullptr;
    ReleaseSRWLockExclusive(&device->sync_lock);
    release_dependency2(retired);
    return found ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

#ifdef OSVGPU_WDDM_FIXTURE
// The transfer fixture exercises internal event ordering. Public event
// commands require a queue family with an eligible execution capability.
static bool event_stage_mask_valid(VkPipelineStageFlags stages)
{
    return stages == VK_PIPELINE_STAGE_TRANSFER_BIT;
}

extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_set_event(VkCommandBuffer command_buffer,
    VkEvent event, VkPipelineStageFlags stage_mask)
{
    if (!command_buffer_recording(command_buffer) || !event ||
        !event_stage_mask_valid(stage_mask)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    VkDevice device = command_buffer->owner;
    AcquireSRWLockShared(&device->sync_lock);
    const bool owned = find_event(device, event) != VK_NULL_HANDLE;
    ReleaseSRWLockShared(&device->sync_lock);
    if (!owned) {
        command_buffer->bad_command = true;
        return;
    }
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::set_event);
    if (!command) return;
    command->event = event;
    command->event_stage = stage_mask;
}

extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_reset_event(VkCommandBuffer command_buffer,
    VkEvent event, VkPipelineStageFlags stage_mask)
{
    if (!command_buffer_recording(command_buffer) || !event ||
        !event_stage_mask_valid(stage_mask)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    VkDevice device = command_buffer->owner;
    AcquireSRWLockShared(&device->sync_lock);
    const bool owned = find_event(device, event) != VK_NULL_HANDLE;
    ReleaseSRWLockShared(&device->sync_lock);
    if (!owned) {
        command_buffer->bad_command = true;
        return;
    }
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::reset_event);
    if (!command) return;
    command->event = event;
    command->event_stage = stage_mask;
}
#endif

static bool graphics_enabled(VkDevice device);

#include "vulkan/compute_sync_scopes.inc"

static bool wddm_wait_stage_mask_valid(VkDevice device, VkPipelineStageFlags stages)
{
    if (!stages && device->synchronization2_feature) return true;
    // The draw stages the device has are valid beside any valid mask.
    const VkPipelineStageFlags rest = stages & ~osvgpu_draw_sync_stages(device);
    if (stages && !rest) return true;
    return wait_scope_valid(rest, compute_enabled(device), graphics_enabled(device));
}
static void release_timeline_submit_values(osvgpu_submission &submission);

static void release_submit_reservations(osvgpu_submission &submission)
{
    while (submission.semaphores) {
        auto *entry = submission.semaphores;
        submission.semaphores = entry->next;
        entry->semaphore->reservation = nullptr;
        std::free(entry);
    }
    release_timeline_submit_values(submission);
}
#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_timeline_snapshot_allocations_before_failure = -1;
static int fixture_timeline_live_arrays = 0;
static void (*fixture_timeline_observer)(const uint64_t *, uint32_t, const uint64_t *, uint32_t) = nullptr;
static HANDLE fixture_timeline_cleanup_entered = nullptr;
static HANDLE fixture_timeline_cleanup_release = nullptr;
extern "C" void osvgpu_vulkan_fixture_timeline_cleanup_observer(HANDLE entered,
    HANDLE release)
{
    fixture_timeline_cleanup_entered = entered;
    fixture_timeline_cleanup_release = release;
}
extern "C" void osvgpu_vulkan_fixture_timeline_observer(
    void (*observer)(const uint64_t *, uint32_t, const uint64_t *, uint32_t))
{
    fixture_timeline_observer = observer;
}
extern "C" int osvgpu_vulkan_fixture_timeline_live_arrays() { return fixture_timeline_live_arrays; }
static void free_timeline_array(void *p)
{
    if (p) --fixture_timeline_live_arrays;
    std::free(p);
}
extern "C" void osvgpu_vulkan_fixture_fail_timeline_snapshot_allocation_after(int count)
{
    fixture_timeline_snapshot_allocations_before_failure = count;
}

#else
static void free_timeline_array(void *p) { std::free(p); }
#endif

static void release_timeline_submit_values(osvgpu_submission &submission)
{
    while (submission.timeline_values) {
        auto *entry = submission.timeline_values;
        submission.timeline_values = entry->next;
        free_timeline_array(entry->wait_values);
        free_timeline_array(entry->signal_values);
        std::free(entry);
    }
}

static void *allocate_timeline_submit_values(size_t bytes)
{
#ifndef OSVGPU_WDDM_FIXTURE
    return std::malloc(bytes);
#else
    if (fixture_timeline_snapshot_allocations_before_failure == 0) return nullptr;
    if (fixture_timeline_snapshot_allocations_before_failure > 0)
        --fixture_timeline_snapshot_allocations_before_failure;
    void *p = std::malloc(bytes);
    if (p) ++fixture_timeline_live_arrays;
    return p;
#endif
}

static VkResult snapshot_timeline_submit_values(VkDevice device,
    osvgpu_submission &submission, uint32_t batch_index, bool allow_timeline = false)
{
    auto &batch = submission.inputs.batches[batch_index];
    const VkTimelineSemaphoreSubmitInfo *timeline_info = nullptr;
    for (auto *chain = static_cast<const VkBaseInStructure *>(batch.pNext);
        chain; chain = chain->pNext) {
        if (chain->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
            if (timeline_info) return VK_ERROR_INITIALIZATION_FAILED;
            timeline_info = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo *>(chain);
        } else if (chain->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO) {
            if (osvgpu_device_api_version < VK_API_VERSION_1_1 && !device->device_group_enabled)
                return VK_ERROR_INITIALIZATION_FAILED;
        } else if (chain->sType != VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO ||
                   osvgpu_device_api_version < VK_API_VERSION_1_1) {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    if (!timeline_info) return VK_SUCCESS;

    bool timeline_wait = false;
    bool timeline_signal = false;
    for (uint32_t i = 0; i < batch.waitSemaphoreCount; ++i) {
        auto *semaphore = find_semaphore(device, batch.pWaitSemaphores[i]);
        if (!semaphore) return VK_ERROR_INITIALIZATION_FAILED;
        timeline_wait = timeline_wait || semaphore->timeline;
    }
    for (uint32_t i = 0; i < batch.signalSemaphoreCount; ++i) {
        auto *semaphore = find_semaphore(device, batch.pSignalSemaphores[i]);
        if (!semaphore) return VK_ERROR_INITIALIZATION_FAILED;
        timeline_signal = timeline_signal || semaphore->timeline;
    }
    if ((timeline_wait && (timeline_info->waitSemaphoreValueCount !=
                batch.waitSemaphoreCount || (batch.waitSemaphoreCount &&
                !timeline_info->pWaitSemaphoreValues))) ||
        (timeline_signal && (timeline_info->signalSemaphoreValueCount !=
                batch.signalSemaphoreCount || (batch.signalSemaphoreCount &&
                !timeline_info->pSignalSemaphoreValues))))
        return VK_ERROR_INITIALIZATION_FAILED;

    auto *snapshot = static_cast<osvgpu_submission_timeline_values *>(
        std::calloc(1, sizeof(osvgpu_submission_timeline_values)));
    if (!snapshot) return VK_ERROR_OUT_OF_HOST_MEMORY;
    snapshot->batch_index = batch_index;
    snapshot->wait_count = timeline_wait ? batch.waitSemaphoreCount : 0;
    snapshot->signal_count = timeline_signal ? batch.signalSemaphoreCount : 0;
    if (snapshot->wait_count) {
        if (snapshot->wait_count > SIZE_MAX / sizeof(uint64_t) ||
            !(snapshot->wait_values = static_cast<uint64_t *>(allocate_timeline_submit_values(
                static_cast<size_t>(snapshot->wait_count) * sizeof(uint64_t))))) {
            std::free(snapshot);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        for (uint32_t i = 0; i < snapshot->wait_count; ++i) {
            const auto *semaphore = find_semaphore(device, batch.pWaitSemaphores[i]);
            snapshot->wait_values[i] = semaphore->timeline ?
                timeline_info->pWaitSemaphoreValues[i] : 0;
        }
    }
    if (snapshot->signal_count) {
        if (snapshot->signal_count > SIZE_MAX / sizeof(uint64_t) ||
            !(snapshot->signal_values = static_cast<uint64_t *>(allocate_timeline_submit_values(
                static_cast<size_t>(snapshot->signal_count) * sizeof(uint64_t))))) {
            free_timeline_array(snapshot->wait_values);
            std::free(snapshot);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        for (uint32_t i = 0; i < snapshot->signal_count; ++i) {
            const auto *semaphore = find_semaphore(device, batch.pSignalSemaphores[i]);
            snapshot->signal_values[i] = semaphore->timeline ?
                timeline_info->pSignalSemaphoreValues[i] : 0;
        }
    }
#ifdef OSVGPU_WDDM_FIXTURE
    if (fixture_timeline_observer)
        fixture_timeline_observer(snapshot->wait_values, snapshot->wait_count,
            snapshot->signal_values, snapshot->signal_count);
#endif
    snapshot->next = submission.timeline_values;
    submission.timeline_values = snapshot;
    // Queue execution may outlive the caller once timeline waits are deferred.
    batch.pNext = nullptr;

    // Fixture coverage snapshots applicable timeline values at preflight;
    // queue execution remains binary-only until deferred waits and lifetimes
    // can be scheduled safely.
    if (!allow_timeline && (timeline_wait || timeline_signal))
        return VK_ERROR_INITIALIZATION_FAILED;
    return VK_SUCCESS;
}
// The device sync lock protects pending batches, their handles, and counters.
static const osvgpu_submission_timeline_values *timeline_batch_values(
    const osvgpu_submission &submission, uint32_t index)
{
    for (auto *entry = submission.timeline_values; entry; entry = entry->next)
        if (entry->batch_index == index) return entry;
    return nullptr;
}

static uint64_t next_queued_timeline_signal(VkDevice device, VkSemaphore semaphore)
{
    for (auto *entry = device->timeline_head; entry; entry = entry->timeline_next) {
        for (uint32_t i = entry->timeline_cursor; i < entry->inputs.initialized; ++i) {
            const auto &batch = entry->inputs.batches[i];
            for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j)
                if (batch.pSignalSemaphores[j] == semaphore)
                    return timeline_batch_values(*entry, i)->signal_values[j];
        }
    }
    return 0;
}

static bool timeline_semaphore_pending(VkDevice device, VkSemaphore semaphore)
{
    if (semaphore->timeline && next_queued_timeline_signal(device, semaphore)) return true;
    for (auto *entry = device->timeline_head; entry; entry = entry->timeline_next) {
        for (uint32_t i = entry->timeline_cursor; i < entry->inputs.initialized; ++i) {
            const auto &batch = entry->inputs.batches[i];
            for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
                if (batch.pWaitSemaphores[j] == semaphore) return true;
            for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j)
                if (batch.pSignalSemaphores[j] == semaphore) return true;
        }
    }
    return false;
}

static void retire_timeline_front(VkDevice device, bool completed)
{
    auto *entry = device->timeline_head;
    device->timeline_head = entry->timeline_next;
    if (!device->timeline_head) device->timeline_tail = nullptr;
    release_submission_layouts(*entry, completed);
    release_submission_commands(*entry, completed);
    release_submission_staging(device, *entry);
    if (entry->fence) {
        entry->fence->in_flight = false;
        entry->fence->signaled = completed;
    }
    release_timeline_submit_values(*entry);
    delete entry;
    WakeAllConditionVariable(&device->sync_changed);
}

#ifdef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
static bool timeline_fifo_submit(VkDevice device, uint32_t count, const VkSubmitInfo *submits)
{
    if (!device->timeline_semaphore_enabled) return false;
    bool has_timeline = false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
        if ((batch.commandBufferCount && !batch.pCommandBuffers) ||
            (batch.waitSemaphoreCount && (!batch.pWaitSemaphores || !batch.pWaitDstStageMask)) ||
            (batch.signalSemaphoreCount && !batch.pSignalSemaphores)) return false;
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j) {
            const auto *sem = find_semaphore(device, batch.pWaitSemaphores[j]);
            if (!sem) return false;
            has_timeline = has_timeline || sem->timeline;
        }
        for (uint32_t j = 0; j < batch.commandBufferCount; ++j)
            if (!batch.pCommandBuffers[j]) return false;
        for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j) {
            const auto *sem = find_semaphore(device, batch.pSignalSemaphores[j]);
            if (!sem) return false;
            has_timeline = has_timeline || sem->timeline;
        }
    }
    // Binary-only and semaphore-free work joins the deferred FIFO only when
    // there is already a timeline predecessor. With no pending head it keeps
    // using the normal synchronous queue-submit path.
    return has_timeline || device->timeline_head != nullptr;
}

static bool timeline_deferred_stream_supported(VkCommandBuffer buffer)
{
    for (auto *command = buffer->commands; command; command = command->next) {
        if (command->type == osvgpu_recorded_command_type::execute) {
            for (uint32_t i = 0; i < command->secondary_count; ++i)
                if (!timeline_deferred_stream_supported(command->secondary_buffers[i]))
                    return false;
        } else if (command->type == osvgpu_recorded_command_type::bind_descriptor_sets ||
            command->type == osvgpu_recorded_command_type::push_descriptor_set) {
            // The executor has no deferred descriptor ownership or descriptor
            // execution contract, so these commands are not admitted here.
            return false;
        }
    }
    return true;
}

#endif

static uint64_t timeline_predecessor_limit(const osvgpu_submission &entry, uint32_t batch_limit,
    VkSemaphore semaphore, uint64_t value)
{
    for (auto *values = entry.timeline_values; values; values = values->next) {
        const uint32_t i = values->batch_index;
        if (i < entry.timeline_cursor || i >= batch_limit) continue;
        const auto &batch = entry.inputs.batches[i];
        // The host must be able to satisfy a predecessor wait before this signal.
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
            if (batch.pWaitSemaphores[j] == semaphore && semaphore->timeline)
                value = std::max(value, values->wait_values[j]);
        for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j)
            if (batch.pSignalSemaphores[j] == semaphore && semaphore->timeline)
                value = std::max(value, values->signal_values[j]);
    }
    return value;
}

static bool projected_binary_state(VkDevice device, VkSemaphore semaphore,
    const osvgpu_submission *candidate, uint32_t candidate_batches)
{
    bool state = semaphore->signaled;
    auto apply = [&](const osvgpu_submission &submission, uint32_t first, uint32_t limit) {
        for (uint32_t i = first; i < limit; ++i) {
            const auto &batch = submission.inputs.batches[i];
            for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
                if (batch.pWaitSemaphores[j] == semaphore) state = false;
            for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j)
                if (batch.pSignalSemaphores[j] == semaphore) state = true;
        }
    };
    for (auto *pending = device->timeline_head; pending; pending = pending->timeline_next)
        apply(*pending, pending->timeline_cursor, pending->inputs.initialized);
    if (candidate) apply(*candidate, 0, candidate_batches);
    return state;
}

static VkResult enqueue_timeline_submit(VkDevice device, uint32_t count,
    const VkSubmitInfo *submits, VkFence fence)
{
    const auto submit_fence = fence ? find_fence(device, fence) : VK_NULL_HANDLE;
    if (fence && (!submit_fence || submit_fence->signaled || submit_fence->in_flight))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *entry = new (std::nothrow) osvgpu_submission{};
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    entry->timeline_queue_owner = device;
    VkResult result = entry->inputs.copy(device, count, submits);
    for (uint32_t i = 0; result == VK_SUCCESS && i < count; ++i) {
        const auto &batch = entry->inputs.batches[i];
        result = snapshot_timeline_submit_values(device, *entry, i, true);
        entry->inputs.batches[i].pNext = nullptr;
        if (result != VK_SUCCESS) break;
        const auto *values = timeline_batch_values(*entry, i);
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
            if (!batch.pWaitSemaphores[j] || batch.pWaitSemaphores[j]->owner != device ||
                (batch.pWaitSemaphores[j]->timeline && (!values || !values->wait_values)))
                result = VK_ERROR_INITIALIZATION_FAILED;
        for (uint32_t j = 0; result == VK_SUCCESS && j < batch.signalSemaphoreCount; ++j)
            if (!batch.pSignalSemaphores[j] || batch.pSignalSemaphores[j]->owner != device ||
                (batch.pSignalSemaphores[j]->timeline && (!values || !values->signal_values)))
                result = VK_ERROR_INITIALIZATION_FAILED;
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
            if (!wddm_wait_stage_mask_valid(device, batch.pWaitDstStageMask[j]))
                result = VK_ERROR_INITIALIZATION_FAILED;
        for (uint32_t j = 0; result == VK_SUCCESS && j < batch.waitSemaphoreCount; ++j) {
            VkSemaphore sem = batch.pWaitSemaphores[j];
            if (sem->timeline) continue;
            if (!projected_binary_state(device, sem, entry, i)) {
                // Signals earlier in this same batch are not visible to waits.
                result = VK_ERROR_INITIALIZATION_FAILED;
            }
            for (uint32_t k = 0; k < j; ++k)
                if (batch.pWaitSemaphores[k] == sem) result = VK_ERROR_INITIALIZATION_FAILED;
        }
        for (uint32_t j = 0; result == VK_SUCCESS && j < batch.signalSemaphoreCount; ++j) {
            VkSemaphore sem = batch.pSignalSemaphores[j];
            if (sem->timeline) continue;
            bool projected = projected_binary_state(device, sem, entry, i);
            for (uint32_t k = 0; k < batch.waitSemaphoreCount; ++k)
                if (batch.pWaitSemaphores[k] == sem) projected = false;
            for (uint32_t k = 0; k < j; ++k)
                if (batch.pSignalSemaphores[k] == sem) projected = true;
            if (projected) result = VK_ERROR_INITIALIZATION_FAILED;
        }
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        bool suspended = false;
        osvgpu_render_scope pending{};
#endif
        for (uint32_t j = 0; result == VK_SUCCESS && j < batch.commandBufferCount; ++j) {
            VkCommandBuffer buffer = batch.pCommandBuffers[j];
            if (!buffer || !buffer->live || buffer->owner != device || !buffer->pool ||
                buffer->pool->owner != device || !buffer->pool->live ||
                buffer->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
                buffer->state != osvgpu_command_state::executable ||
#ifdef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
                !timeline_deferred_stream_supported(buffer) ||
#endif
                ((buffer->usage & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) &&
                    buffer->submitted_once)) {
                result = VK_ERROR_INITIALIZATION_FAILED;
                break;
            }
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
            if (!validate_dynamic_batch_buffer(buffer, suspended, pending)) {
                result = VK_ERROR_INITIALIZATION_FAILED;
                break;
            }
#endif
            result = validate_recorded_stream(device, *entry, buffer, nullptr);
            if (result == VK_SUCCESS)
                result = pin_recorded_stream_resources(*entry, buffer);
        }
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        if (suspended) result = VK_ERROR_INITIALIZATION_FAILED;
#endif
        for (uint32_t j = 0; result == VK_SUCCESS && j < batch.signalSemaphoreCount; ++j) {
            VkSemaphore sem = batch.pSignalSemaphores[j];
            if (!sem->timeline) continue;
            uint64_t limit = read_timeline_value(sem);
            for (auto *pending = device->timeline_head; pending; pending = pending->timeline_next)
                limit = timeline_predecessor_limit(*pending, pending->inputs.initialized, sem, limit);
            limit = timeline_predecessor_limit(*entry, i, sem, limit);
            for (uint32_t k = 0; k < batch.waitSemaphoreCount; ++k)
                if (batch.pWaitSemaphores[k] == sem)
                    limit = std::max(limit, values->wait_values[k]);
            for (uint32_t k = 0; k < j; ++k)
                if (batch.pSignalSemaphores[k] == sem) result = VK_ERROR_INITIALIZATION_FAILED;
            if (values->signal_values[j] <= limit) result = VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    if (result != VK_SUCCESS) {
        release_submission_layouts(*entry, false);
        release_submission_commands(*entry, false);
        release_timeline_submit_values(*entry);
        delete entry;
        return result;
    }
    entry->fence = submit_fence;
    if (submit_fence) submit_fence->in_flight = true;
    if (device->timeline_tail) device->timeline_tail->timeline_next = entry;
    else device->timeline_head = entry;
    device->timeline_tail = entry;
#ifdef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    progress_timeline_queue(device);
#else
    device->timeline_progress_requested = true;
    WakeAllConditionVariable(&device->sync_changed);
#endif
    return device->lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_semaphore_allocations_before_failure = -1;
extern "C" void osvgpu_vulkan_fixture_fail_semaphore_allocation_after(int count)
{
    fixture_semaphore_allocations_before_failure = count;
}
#endif

static VkResult reserve_planned_semaphore(VkDevice device, osvgpu_submission &submission,
    VkSemaphore handle, osvgpu_submission_semaphore *&entry)
{
    VkSemaphore semaphore = find_semaphore(device, handle);
    // Queue timeline operations require deferred scheduling and lifetime support.
    if (!semaphore || semaphore->timeline ||
        (semaphore->reservation && semaphore->reservation != &submission))
        return VK_ERROR_INITIALIZATION_FAILED;
    for (entry = submission.semaphores; entry; entry = entry->next)
        if (entry->semaphore == semaphore) return VK_SUCCESS;
#ifdef OSVGPU_WDDM_FIXTURE
    if (fixture_semaphore_allocations_before_failure == 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (fixture_semaphore_allocations_before_failure > 0)
        --fixture_semaphore_allocations_before_failure;
#endif
    entry = static_cast<osvgpu_submission_semaphore *>(
        std::calloc(1, sizeof(osvgpu_submission_semaphore)));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    entry->semaphore = semaphore;
    entry->planned_signaled = semaphore->signaled;
    entry->next = submission.semaphores;
    submission.semaphores = entry;
    semaphore->reservation = &submission;
    return VK_SUCCESS;
}

// vulkan/queue_worker.inc
static void join_queue_worker(VkDevice device);

// queue_busy covers a submission until it has retired, including one that the
// queue worker still executes after vkQueueSubmit returned. A failed submission
// permanently loses this device.
static VKAPI_ATTR VkResult VKAPI_CALL queue_wait_idle(VkQueue queue)
{
    if (!queue || !queue->owner || queue != &queue->owner->queue)
        return VK_ERROR_INITIALIZATION_FAILED;
    VkDevice device = queue->owner;
    AcquireSRWLockExclusive(&device->sync_lock);
    while ((device->queue_busy
        || device->timeline_head
        ) && !device->lost) {
        if (!SleepConditionVariableSRW(&device->sync_changed,
                &device->sync_lock, INFINITE, 0)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_UNKNOWN;
        }
    }
    const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    ReleaseSRWLockExclusive(&device->sync_lock);
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL device_wait_idle(VkDevice device)
{
    if (!device) return VK_ERROR_INITIALIZATION_FAILED;
    return queue_wait_idle(&device->queue);
}

static VkDeviceSize buffer_capacity(VkDevice device, VkBufferUsageFlags usage)
{
    if ((usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) && device->transfer &&
        device->transfer->backend.isolated_general_compute &&
        device->transfer->backend.full_cube_backing)
        return osvgpu_large_storage_buffer_bytes;
    return osvgpu_wddm_max_buffer_bytes;
}

static bool round_buffer_requirements(VkDeviceSize size, VkDeviceSize &rounded,
    VkDeviceSize byte_limit = osvgpu_wddm_max_buffer_bytes)
{
    if (!size || size > byte_limit ||
        size > UINT64_MAX - (osvgpu_page_bytes - 1))
        return false;
    rounded = (size + osvgpu_page_bytes - 1) & ~(osvgpu_page_bytes - 1);
    return rounded <= byte_limit;
}

// `pitch_alignment` rounds each row up, for images a texture header reads.
static bool image_storage_requirements(VkDevice device, const VkImageCreateInfo &info,
    VkDeviceSize &size, VkDeviceSize &rounded, uint32_t pitch_alignment = 1)
{
    if (!info.extent.width || !info.extent.height || !info.extent.depth ||
        !info.arrayLayers || (info.imageType == VK_IMAGE_TYPE_1D && info.extent.height != 1))
        return false;
    const uint32_t texel = linear_texel_bytes(info.format);
    if (!texel) return false;
    const uint64_t planes = uint64_t{info.extent.depth} * info.arrayLayers;
    const VkDeviceSize row = (static_cast<VkDeviceSize>(info.extent.width) * texel +
        pitch_alignment - 1) / pitch_alignment * pitch_alignment;
    if (row > UINT64_MAX / info.extent.height) return false;
    VkDeviceSize plane_bytes = row * info.extent.height;
    if (pitch_alignment > 1 && (info.imageType == VK_IMAGE_TYPE_3D || info.arrayLayers > 1)) {
        if (plane_bytes > UINT64_MAX - OSVGPU_SPIRV_TEXTURE_PLANE_ALIGNMENT) return false;
        plane_bytes = osvgpu_spirv_texture_plane_bytes(plane_bytes);
    }
    if (plane_bytes > UINT64_MAX / planes) return false;
    size = plane_bytes * planes;
    const bool large = (!(info.usage & VK_IMAGE_USAGE_SAMPLED_BIT) ||
        info.imageType == VK_IMAGE_TYPE_3D || info.arrayLayers > 1) &&
        device->transfer && device->transfer->backend.large_image_backing;
    const bool full_cube = large && info.flags == VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT &&
        device->transfer->backend.full_cube_backing;
    return round_buffer_requirements(size, rounded, full_cube ? OSVGPU_FULL_CUBE_MAX_BYTES :
        large ? OSVGPU_LARGE_IMAGE_MAX_BYTES : osvgpu_wddm_max_buffer_bytes);
}

static bool supported_linear_image_create_info(const VkImageCreateInfo *info,
    VkImageUsageFlags enabled_usage = 0, uint32_t cube_limit = transfer_image_cube_limit,
    bool large_layers = false)
{
    if (!info || info->sType != VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO || info->pNext)
        return false;
    const bool cube = info->flags == VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT &&
        info->imageType == VK_IMAGE_TYPE_2D;
    const bool volume = info->imageType == VK_IMAGE_TYPE_3D && !info->flags;
    if (cube || volume) {
        constexpr VkImageUsageFlags transfer =
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if ((info->usage & ~(transfer | enabled_usage)) ||
            (cube && (info->arrayLayers != transfer_image_cube_faces ||
                info->extent.width != info->extent.height ||
                info->extent.width > cube_limit || info->extent.depth != 1)) ||
            (volume && (info->arrayLayers != 1 || info->extent.width > transfer_image_3d_limit ||
                info->extent.height > transfer_image_3d_limit ||
                info->extent.depth > transfer_image_3d_limit)))
            return false;
    } else if (info->flags || !info->arrayLayers || info->extent.depth != 1 ||
        (info->imageType != VK_IMAGE_TYPE_1D && info->imageType != VK_IMAGE_TYPE_2D) ||
        (info->arrayLayers != 1 && (!large_layers ||
            info->imageType != VK_IMAGE_TYPE_2D ||
            info->format != VK_FORMAT_R8G8B8A8_UNORM ||
            info->arrayLayers > OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS ||
            (info->usage & ~(VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))))) {
        return false;
    }
    if (!linear_texel_bytes(info->format) ||
        (info->format != VK_FORMAT_R8_UNORM && (info->usage & VK_IMAGE_USAGE_SAMPLED_BIT) &&
            !(enabled_usage & VK_IMAGE_USAGE_SAMPLED_BIT)) ||
        info->tiling != VK_IMAGE_TILING_LINEAR || !info->usage ||
        (info->usage & ~(supported_image_usage | enabled_usage)) || info->mipLevels != 1 ||
        info->samples != VK_SAMPLE_COUNT_1_BIT ||
        info->sharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        info->queueFamilyIndexCount || info->pQueueFamilyIndices ||
        (info->initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
            info->initialLayout != VK_IMAGE_LAYOUT_PREINITIALIZED))
        return false;
    return true;
}

[[maybe_unused]] static void linear_image_subresource_layout(uint32_t width, uint32_t height,
    const VkImageSubresource *subresource, VkSubresourceLayout *out)
{
    if (!out) return;
    *out = {};
    if (!subresource || subresource->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
        subresource->mipLevel || subresource->arrayLayer || !width || !height ||
        width > UINT64_MAX / height)
        return;
    out->rowPitch = width;
    out->size = static_cast<VkDeviceSize>(width) * height;
    out->arrayPitch = out->size;
    out->depthPitch = out->size;
}

static void unlink_buffer(VkDevice device, VkBuffer buffer)
{
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->owned_buffers;
    while (*link && *link != buffer) link = &(*link)->next;
    if (*link == buffer) *link = buffer->next;
    buffer->next = nullptr;
    ReleaseSRWLockExclusive(&device->sync_lock);
}

static VkDescriptorSetLayout find_descriptor_set_layout(VkDevice device,
    VkDescriptorSetLayout layout)
{
    for (VkDescriptorSetLayout item = device ? device->descriptor_set_layouts : nullptr;
         item; item = item->next)
        if (item == layout) return item;
    return nullptr;
}

static VkPipelineLayout find_pipeline_layout(VkDevice device, VkPipelineLayout layout)
{
    for (VkPipelineLayout item = device ? device->pipeline_layouts : nullptr;
         item; item = item->next)
        if (item == layout) return item;
    return nullptr;
}

#include "vulkan/immutable_samplers.inc"

static void release_descriptor_set_layout(VkDescriptorSetLayout layout,
    const VkAllocationCallbacks &allocator)
{
    if (!layout) return;
#ifdef OSVGPU_WDDM_FIXTURE
    free_vulkan_array(layout->descriptor_buffer_binding_offsets, allocator);
#endif
    free_vulkan_array(layout->bindings, allocator);
    free_vulkan_object(layout, allocator);
}

static void release_pipeline_layout(VkPipelineLayout layout,
    const VkAllocationCallbacks &allocator);

static void release_descriptor_update_template(VkDescriptorUpdateTemplate handle,
    const VkAllocationCallbacks &allocator)
{
    if (!handle) return;
    free_vulkan_array(handle->entries, allocator);
    release_pipeline_layout(handle->pipeline_layout, allocator);
    free_vulkan_object(handle, allocator);
}

static void release_pipeline_layout(VkPipelineLayout layout,
    const VkAllocationCallbacks &allocator)
{
    if (!layout) return;
    if (layout->set_layouts)
        for (uint32_t i = 0; i < layout->set_layout_count; ++i) {
            free_vulkan_array(layout->set_layouts[i].bindings, allocator);
#ifdef OSVGPU_WDDM_FIXTURE
            free_vulkan_array(layout->set_layouts[i].descriptor_buffer_binding_offsets,
                allocator);
#endif
        }
    free_vulkan_array(layout->set_layouts, allocator);
    free_vulkan_array(layout->push_constant_ranges, allocator);
    free_vulkan_object(layout, allocator);
}

static bool descriptor_type_index(VkDescriptorType type, size_t &index)
{
    switch (type) {
    case VK_DESCRIPTOR_TYPE_SAMPLER: index = VK_DESCRIPTOR_TYPE_SAMPLER; return true;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        index = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; return true;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: index = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; return true;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: index = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; return true;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        index = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; return true;
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        index = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER; return true;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: index = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; return true;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: index = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; return true;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
        index = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; return true;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
        index = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; return true;
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        index = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; return true;
    default: return false;
    }
}

static bool descriptor_layout_counts(VkDescriptorSetLayout layout,
    uint64_t *counts)
{
    if (!layout || !counts) return false;
    std::memset(counts, 0, sizeof(uint64_t) * osvgpu_descriptor_type_count);
    for (uint32_t i = 0; i < layout->binding_count; ++i) {
        size_t index = 0;
        const auto &binding = layout->bindings[i];
        if (!descriptor_type_index(binding.descriptorType, index) ||
            binding.descriptorCount > UINT64_MAX - counts[index])
            return false;
        counts[index] += binding.descriptorCount;
    }
    return true;
}

static VkDescriptorPool find_descriptor_pool(VkDevice device, VkDescriptorPool pool)
{
    for (VkDescriptorPool item = device ? device->descriptor_pools : nullptr;
         item; item = item->next)
        if (item == pool) return item;
    return nullptr;
}

static VkDescriptorSet find_descriptor_set(VkDescriptorPool pool, VkDescriptorSet set)
{
    for (VkDescriptorSet item = pool ? pool->sets : nullptr; item; item = item->next)
        if (item == set) return item;
    return nullptr;
}

static VkDescriptorSet find_device_descriptor_set(VkDevice device, VkDescriptorSet set)
{
    for (VkDescriptorPool pool = device ? device->descriptor_pools : nullptr;
         pool; pool = pool->next)
        if (find_descriptor_set(pool, set) && set->owner == device) return set;
    return VK_NULL_HANDLE;
}

static bool descriptor_set_layout_compatible(const osvgpu_pipeline_set_layout &layout,
    VkDescriptorSet set)
{
    if ((layout.flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) ||
        !set || layout.flags != set->layout_flags ||
        layout.binding_count != set->binding_count) return false;
    for (uint32_t i = 0; i < layout.binding_count; ++i) {
        const auto &expected = layout.bindings[i];
        const auto &actual = set->bindings[i];
        if (expected.binding != actual.binding ||
            expected.descriptorType != actual.descriptorType ||
            expected.descriptorCount != actual.descriptorCount ||
            expected.stageFlags != actual.stageFlags ||
            !same_immutable_samplers(expected, actual))
            return false;
    }
    return true;
}

static uint64_t descriptor_dynamic_offset_count(VkDescriptorSet set)
{
    uint64_t count = 0;
    for (uint32_t i = 0; set && i < set->binding_count; ++i)
        if (set->bindings[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
            set->bindings[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
            count += set->bindings[i].descriptorCount;
    return count;
}

static uint64_t descriptor_dynamic_offset_alignment(VkDescriptorSet set)
{
    uint64_t alignment = 1;
    for (uint32_t i = 0; set && i < set->binding_count; ++i)
        if (set->bindings[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
            set->bindings[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
            alignment = 4;
    return alignment;
}

static bool descriptor_payload_index(VkDescriptorSet set, uint32_t binding,
    uint32_t element, uint64_t &index)
{
    if (!set) return false;
    for (uint32_t i = 0; i < set->binding_count; ++i) {
        const auto &definition = set->bindings[i];
        if (definition.binding != binding) continue;
        if (element >= definition.descriptorCount) return false;
        size_t type_index = 0;
        if (!descriptor_type_index(definition.descriptorType, type_index)) return false;
        uint64_t base = 0;
        for (size_t j = 0; j < type_index; ++j)
            base += set->descriptor_counts[j];
        for (uint32_t j = 0; j < i; ++j)
            if (set->bindings[j].descriptorType == definition.descriptorType)
                base += set->bindings[j].descriptorCount;
        index = base + element;
        return index < set->payload_count;
    }
    return false;
}

static bool descriptor_range_binding(const VkDescriptorSetLayoutBinding *bindings,
    uint32_t binding_count, uint32_t binding_number, uint32_t element,
    uint32_t offset, VkDescriptorType type, uint32_t &result_binding,
    uint32_t &result_element)
{
    const VkDescriptorSetLayoutBinding *first = nullptr;
    for (uint32_t i = 0; i < binding_count; ++i)
        if (bindings[i].binding == binding_number) first = &bindings[i];
    if (!first || first->descriptorType != type || element >= first->descriptorCount)
        return false;
    uint64_t position = static_cast<uint64_t>(element) + offset;
    const auto *current = first;
    while (position >= current->descriptorCount) {
        position -= current->descriptorCount;
        const uint32_t previous_number = current->binding;
        current = nullptr;
        for (uint32_t i = 0; i < binding_count; ++i)
            if (bindings[i].binding > previous_number &&
                (!current || bindings[i].binding < current->binding))
                current = &bindings[i];
        if (!current) return false;
        if (current->descriptorCount &&
            (current->descriptorType != type || current->stageFlags != first->stageFlags ||
             // VUID-VkWriteDescriptorSet-descriptorCount-00318: all or none.
             !current->pImmutableSamplers != !first->pImmutableSamplers)) return false;
    }
    result_binding = current->binding;
    result_element = static_cast<uint32_t>(position);
    return true;
}

static bool descriptor_template_layout_compatible(VkPipelineLayout first,
    VkPipelineLayout second, uint32_t set)
{
    if (!first || !second || set >= first->set_layout_count ||
        set >= second->set_layout_count ||
        first->push_constant_range_count != second->push_constant_range_count)
        return false;
    if (first->push_constant_range_count && std::memcmp(first->push_constant_ranges,
            second->push_constant_ranges,
            static_cast<size_t>(first->push_constant_range_count) *
                sizeof(VkPushConstantRange))) return false;
    for (uint32_t i = 0; i <= set; ++i) {
        const auto &a = first->set_layouts[i];
        const auto &b = second->set_layouts[i];
        if (a.flags != b.flags || a.binding_count != b.binding_count) return false;
        for (uint32_t j = 0; j < a.binding_count; ++j) {
            const auto &binding = a.bindings[j];
            const VkDescriptorSetLayoutBinding *match = nullptr;
            for (uint32_t k = 0; k < b.binding_count; ++k)
                if (b.bindings[k].binding == binding.binding) {
                    match = &b.bindings[k];
                    break;
                }
            if (!match || match->descriptorType != binding.descriptorType ||
                match->descriptorCount != binding.descriptorCount ||
                match->stageFlags != binding.stageFlags ||
                !same_immutable_samplers(*match, binding))
                return false;
        }
    }
    return true;
}

static bool decode_descriptor_template(const VkDescriptorUpdateTemplateEntry *entries,
    uint32_t entry_count, const VkDescriptorSetLayoutBinding *bindings,
    uint32_t binding_count, const void *data, VkDescriptorSet destination,
    VkWriteDescriptorSet **out_writes, uint32_t *out_write_count)
{
    if (!out_writes || !out_write_count) return false;
    *out_writes = nullptr;
    *out_write_count = 0;
    uint64_t descriptor_count = 0;
    for (uint32_t i = 0; i < entry_count; ++i) {
        if (!entries[i].descriptorCount ||
            entries[i].descriptorCount > UINT32_MAX - descriptor_count)
            return false;
        descriptor_count += entries[i].descriptorCount;
    }
    if ((descriptor_count && !data) || descriptor_count > SIZE_MAX / sizeof(VkWriteDescriptorSet))
        return false;
    auto *writes = static_cast<VkWriteDescriptorSet *>(std::calloc(
        static_cast<size_t>(descriptor_count), sizeof(VkWriteDescriptorSet)));
    if (descriptor_count && !writes) return false;
    const uintptr_t base = reinterpret_cast<uintptr_t>(data);
    size_t write_count = 0;
    for (uint32_t i = 0; i < entry_count; ++i) {
        const auto &entry = entries[i];
        size_t element_size = 0;
        if (!descriptor_payload_type(entry.descriptorType, element_size)) {
            std::free(writes);
            return false;
        }
        const size_t stride = entry.stride;
        for (uint32_t n = 0; n < entry.descriptorCount; ++n) {
            if (stride && n > (SIZE_MAX - entry.offset) / stride) {
                std::free(writes);
                return false;
            }
            const size_t offset = entry.offset + stride * n;
            uint32_t target_binding = 0, target_element = 0;
            if (offset > UINTPTR_MAX - base ||
                element_size > UINTPTR_MAX - (base + offset) ||
                !descriptor_range_binding(bindings, binding_count, entry.dstBinding,
                    entry.dstArrayElement, n, entry.descriptorType, target_binding,
                    target_element)) {
                std::free(writes);
                return false;
            }
            const void *source = reinterpret_cast<const void *>(base + offset);
            auto &write = writes[write_count++];
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = destination;
            write.dstBinding = target_binding;
            write.dstArrayElement = target_element;
            write.descriptorCount = 1;
            write.descriptorType = entry.descriptorType;
            if (entry.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
                entry.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                entry.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                entry.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                entry.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)
                write.pImageInfo = static_cast<const VkDescriptorImageInfo *>(source);
            else if (entry.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
                entry.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
                write.pTexelBufferView = static_cast<const VkBufferView *>(source);
            else
                write.pBufferInfo = static_cast<const VkDescriptorBufferInfo *>(source);
        }
    }
    *out_writes = writes;
    *out_write_count = static_cast<uint32_t>(write_count);
    return true;
}

static bool descriptor_range_index(VkDescriptorSet set, uint32_t binding_number,
    uint32_t element, uint32_t offset, VkDescriptorType type, uint64_t &index)
{
    uint32_t binding = 0, array_element = 0;
    return descriptor_range_binding(set->bindings, set->binding_count, binding_number,
        element, offset, type, binding, array_element) &&
        descriptor_payload_index(set, binding, array_element, index);
}

static bool descriptor_payload_type(VkDescriptorType type, size_t &size)
{
    switch (type) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
        size = sizeof(VkDescriptorImageInfo); return true;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        size = sizeof(VkDescriptorImageInfo); return true;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        size = sizeof(VkDescriptorImageInfo); return true;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        size = sizeof(VkBufferView); return true;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
        size = sizeof(VkDescriptorBufferInfo); return true;
    default:
        return false;
    }
}

// The immutable sampler of the element a descriptor range reaches, or null.
static VkSampler descriptor_immutable_sampler(
    const VkDescriptorSetLayoutBinding *bindings, uint32_t binding_count,
    uint32_t binding_number, uint32_t element, uint32_t offset, VkDescriptorType type)
{
    uint32_t binding = 0, array_element = 0;
    if (!descriptor_range_binding(bindings, binding_count, binding_number, element,
            offset, type, binding, array_element)) return VK_NULL_HANDLE;
    for (uint32_t i = 0; i < binding_count; ++i)
        if (bindings[i].binding == binding)
            return bindings[i].pImmutableSamplers
                ? bindings[i].pImmutableSamplers[array_element] : VK_NULL_HANDLE;
    return VK_NULL_HANDLE;
}

struct osvgpu_descriptor_update {
    VkDescriptorSet set;
    uint64_t index;
    const void *bytes;
    size_t size;
    uint8_t *prepared;
    uint64_t buffer_generation;
    // Non-null: the sampler of the resulting descriptor, whatever bytes hold.
    VkSampler immutable;
};

#ifdef OSVGPU_RECORDING_FIXTURE
// vulkan/recording_reference_checks.inc, included once its lookups exist.
static bool fixture_descriptor_reference_valid(VkDevice device, VkDescriptorType type,
    const void *payload, bool immutable);
#endif

static VKAPI_ATTR void VKAPI_CALL update_descriptor_sets(VkDevice device,
    uint32_t write_count, const VkWriteDescriptorSet *writes,
    uint32_t copy_count, const VkCopyDescriptorSet *copies)
{
    if (!device || (write_count && !writes) || (copy_count && !copies)) return;
    uint64_t update_count = 0;
    for (uint32_t i = 0; i < write_count; ++i)
        update_count += writes[i].descriptorCount;
    for (uint32_t i = 0; i < copy_count; ++i)
        update_count += copies[i].descriptorCount;
    if (update_count > SIZE_MAX / sizeof(osvgpu_descriptor_update)) return;
    auto *updates = static_cast<osvgpu_descriptor_update *>(
        std::calloc(static_cast<size_t>(update_count), sizeof(osvgpu_descriptor_update)));
    if (update_count && !updates) return;
    size_t count = 0;
    bool valid = true;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (uint32_t i = 0; valid && i < write_count; ++i) {
        const auto &write = writes[i];
        if (write.sType != VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET || write.pNext ||
            !write.descriptorCount || !write.dstSet) {
            valid = false; break;
        }
        VkDescriptorSet set = nullptr;
        for (VkDescriptorPool pool = device->descriptor_pools; pool && !set;
             pool = pool->next)
            set = find_descriptor_set(pool, write.dstSet);
        size_t element_size = 0;
        if (!set || set->owner != device ||
            !descriptor_payload_type(write.descriptorType, element_size)) {
            valid = false; break;
        }
        const bool image_type = write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        const bool texel_type = write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        if ((image_type && !write.pImageInfo) || (texel_type && !write.pTexelBufferView) ||
            (!image_type && !texel_type && !write.pBufferInfo)) {
            valid = false; break;
        }
        const void *source = image_type ? static_cast<const void *>(write.pImageInfo) :
            texel_type ? static_cast<const void *>(write.pTexelBufferView) :
            static_cast<const void *>(write.pBufferInfo);
        for (uint32_t n = 0; n < write.descriptorCount; ++n) {
            uint64_t index = 0;
            if (!descriptor_range_index(set, write.dstBinding,
                    write.dstArrayElement, n, write.descriptorType, index)) { valid = false; break; }
            const auto *bytes = static_cast<const uint8_t *>(source) + element_size * n;
            uint64_t generation = 0;
            if (write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                (compute_enabled(device) && write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)) {
                VkDescriptorBufferInfo info;
                std::memcpy(&info, bytes, sizeof(info));
                for (auto *buffer = device->owned_buffers; buffer; buffer = buffer->next) {
                    if (buffer == info.buffer) {
                        if (buffer->live && !buffer->destroy_requested && !buffer->destroying)
                            generation = buffer->generation;
                        break;
                    }
                }
            }
            if (write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
                VkDescriptorImageInfo info;
                std::memcpy(&info, bytes, sizeof(info));
                if (const VkImageView view = find_live_image_view(device, info.imageView))
                    generation = view->serial;
            }
            if (write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
                VkBufferView written;
                std::memcpy(&written, bytes, sizeof(written));
                if (const VkBufferView view = find_live_buffer_view(device, written))
                    generation = view->serial;
            }
            const VkSampler immutable = descriptor_immutable_sampler(set->bindings,
                set->binding_count, write.dstBinding, write.dstArrayElement, n,
                write.descriptorType);
            // VUID-VkWriteDescriptorSet-descriptorType-02752
            if (immutable && write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER) {
                valid = false; break;
            }
#ifdef OSVGPU_RECORDING_FIXTURE
            if (!fixture_descriptor_reference_valid(device, write.descriptorType, bytes,
                    immutable != VK_NULL_HANDLE)) {
                valid = false; break;
            }
#endif
            updates[count++] = {set, index, bytes, element_size, nullptr, generation,
                immutable};
        }
    }
    for (uint32_t i = 0; valid && i < copy_count; ++i) {
        const auto &copy = copies[i];
        if (copy.sType != VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET || copy.pNext ||
            !copy.descriptorCount || !copy.srcSet || !copy.dstSet) {
            valid = false; break;
        }
        VkDescriptorSet src = nullptr, dst = nullptr;
        for (VkDescriptorPool pool = device->descriptor_pools; pool; pool = pool->next) {
            if (!src) src = find_descriptor_set(pool, copy.srcSet);
            if (!dst) dst = find_descriptor_set(pool, copy.dstSet);
        }
        const VkDescriptorSetLayoutBinding *source_binding = nullptr, *destination_binding = nullptr;
        if (src) for (uint32_t b = 0; b < src->binding_count; ++b)
            if (src->bindings[b].binding == copy.srcBinding) source_binding = &src->bindings[b];
        if (dst) for (uint32_t b = 0; b < dst->binding_count; ++b)
            if (dst->bindings[b].binding == copy.dstBinding) destination_binding = &dst->bindings[b];
        if (!src || !dst || src->owner != device || dst->owner != device ||
            !source_binding || !destination_binding ||
            source_binding->descriptorType != destination_binding->descriptorType) {
            valid = false; break;
        }
        for (uint32_t n = 0; n < copy.descriptorCount; ++n) {
            uint64_t src_index = 0, dst_index = 0;
            if (!descriptor_range_index(src, copy.srcBinding, copy.srcArrayElement, n,
                    source_binding->descriptorType, src_index) ||
                !descriptor_range_index(dst, copy.dstBinding, copy.dstArrayElement, n,
                    destination_binding->descriptorType, dst_index)) { valid = false; break; }
            size_t payload_size = 0;
            if (!descriptor_payload_type(source_binding->descriptorType, payload_size)) {
                valid = false; break;
            }
            VkSampler immutable = descriptor_immutable_sampler(dst->bindings,
                dst->binding_count, copy.dstBinding, copy.dstArrayElement, n,
                destination_binding->descriptorType);
            // VUID-VkCopyDescriptorSet-dstBinding-02753
            if (immutable &&
                destination_binding->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER) {
                valid = false; break;
            }
            const void *source = &src->payloads[src_index];
            uint64_t generation = src->payloads[src_index].buffer_generation;
            VkSampler source_sampler = VK_NULL_HANDLE;
            for (size_t j = count; j > 0; --j) {
                if (updates[j - 1].set == src && updates[j - 1].index == src_index) {
                    source = updates[j - 1].bytes;
                    generation = updates[j - 1].buffer_generation;
                    source_sampler = updates[j - 1].immutable;
                    break;
                }
            }
            // A combined descriptor with an immutable sampler keeps it; copied
            // elsewhere, it takes that sampler along.
            if (!immutable) immutable = source_sampler;
            updates[count++] = {dst, dst_index, source, payload_size, nullptr, generation,
                immutable};
        }
    }
    for (size_t i = 0; valid && i < count; ++i) {
        auto &update = updates[i];
        if (!update.bytes || !update.size) continue;
        auto *prepared = allocate_vulkan_array<osvgpu_descriptor_payload>(
            update.set->pool->allocator.pfnAllocation ? &update.set->pool->allocator : nullptr,
            1, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
        if (!prepared) { valid = false; break; }
        std::memset(prepared, 0, sizeof(*prepared));
        std::memcpy(prepared, update.bytes, update.size);
        prepared->buffer_generation = update.buffer_generation;
        if (update.immutable) prepared->image.sampler = update.immutable;
        update.prepared = reinterpret_cast<uint8_t *>(prepared);
    }
    if (valid) {
        for (size_t i = 0; i < count; ++i) {
            auto &update = updates[i];
            if (!update.prepared) continue;
            update.set->payloads[update.index] = *reinterpret_cast<osvgpu_descriptor_payload *>(
                update.prepared);
        }
    }
    for (size_t i = 0; i < count; ++i)
        free_vulkan_array(reinterpret_cast<osvgpu_descriptor_payload *>(updates[i].prepared),
            updates[i].set->pool->allocator);
    ReleaseSRWLockExclusive(&device->sync_lock);
    std::free(updates);
}

static void release_descriptor_set(VkDescriptorSet set,
    const VkAllocationCallbacks &allocator)
{
    if (!set) return;
    private_data_forget(set->owner, VK_OBJECT_TYPE_DESCRIPTOR_SET,
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(set)));
    free_vulkan_array(set->payloads, allocator);
    free_vulkan_array(set->bindings, allocator);
    free_vulkan_object(set, allocator);
}

static void release_descriptor_set_list(VkDescriptorSet sets,
    const VkAllocationCallbacks &allocator)
{
    while (sets) {
        VkDescriptorSet next = sets->next;
        release_descriptor_set(sets, allocator);
        sets = next;
    }
}

static void release_descriptor_pool(VkDescriptorPool pool,
    const VkAllocationCallbacks &pool_allocator,
    const VkAllocationCallbacks &object_allocator)
{
    if (!pool) return;
    release_descriptor_set_list(pool->sets, pool_allocator);
    free_vulkan_object(pool, object_allocator);
}

static bool valid_core_shader_stages(VkShaderStageFlags stages)
{
    if (stages == VK_SHADER_STAGE_ALL) return true;
    const VkShaderStageFlags core = VK_SHADER_STAGE_VERTEX_BIT |
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | VK_SHADER_STAGE_GEOMETRY_BIT |
        VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    return (stages & ~core) == 0;
}

static bool valid_core_descriptor_type(VkDescriptorType type)
{
    return type >= VK_DESCRIPTOR_TYPE_SAMPLER &&
        type <= VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
}

// Private placeholder representation for the currently supported sampler-only
// subset. It contains canonical sampler state bytes, never a CPU object address.
struct osvgpu_sampler_descriptor_bytes {
    uint32_t magic;
    uint32_t version;
    uint32_t filter_address;
    uint32_t compare_border;
    uint32_t lod_bits[3];
};
static constexpr VkDeviceSize osvgpu_sampler_descriptor_size =
    sizeof(osvgpu_sampler_descriptor_bytes);

[[maybe_unused]] static bool encode_sampler_descriptor(VkDevice device, VkSampler handle,
    void *destination, size_t capacity)
{
    if (!device || !handle || !destination ||
        capacity != osvgpu_sampler_descriptor_size) return false;
    osvgpu_sampler_descriptor_bytes encoded{};
    AcquireSRWLockShared(&device->sync_lock);
    VkSampler sampler = device->samplers;
    while (sampler && sampler != handle) sampler = sampler->next;
    if (!sampler || sampler->owner != device) {
        ReleaseSRWLockShared(&device->sync_lock);
        return false;
    }
    const auto &info = sampler->create_info;
    encoded.magic = 0x53414d50;
    encoded.version = 1;
    encoded.filter_address = static_cast<uint32_t>(info.magFilter) |
        (static_cast<uint32_t>(info.minFilter) << 2) |
        (static_cast<uint32_t>(info.mipmapMode) << 4) |
        (static_cast<uint32_t>(info.addressModeU) << 6) |
        (static_cast<uint32_t>(info.addressModeV) << 10) |
        (static_cast<uint32_t>(info.addressModeW) << 14);
    const VkCompareOp compare = info.compareEnable ? info.compareOp : VK_COMPARE_OP_NEVER;
    const bool uses_border = info.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
        info.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
        info.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    const VkBorderColor border = uses_border ?
        info.borderColor : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    encoded.compare_border = static_cast<uint32_t>(info.compareEnable) |
        (static_cast<uint32_t>(compare) << 1) |
        (static_cast<uint32_t>(border) << 5) |
        (static_cast<uint32_t>(info.unnormalizedCoordinates) << 9);
    std::memcpy(&encoded.lod_bits[0], &info.mipLodBias, sizeof(float));
    std::memcpy(&encoded.lod_bits[1], &info.minLod, sizeof(float));
    std::memcpy(&encoded.lod_bits[2], &info.maxLod, sizeof(float));
    ReleaseSRWLockShared(&device->sync_lock);
    std::memcpy(destination, &encoded, sizeof(encoded));
    return true;
}

#ifdef OSVGPU_WDDM_FIXTURE
static bool encode_descriptor_fixture(VkDevice device, VkDescriptorType type,
    VkSampler sampler, void *destination, size_t capacity)
{
    if (type != VK_DESCRIPTOR_TYPE_SAMPLER) return false;
    return encode_sampler_descriptor(device, sampler, destination, capacity);
}
#endif

#ifdef OSVGPU_WDDM_FIXTURE
// Build a stable per-layout offset table from implementation-selected encoded
// descriptor byte sizes. vkGetDescriptorEXT and descriptor properties are not
// exposed yet, so production does not call this until its byte encoder and
// reported sizes share this same representation.
static bool descriptor_buffer_layout_calculate(VkDescriptorSetLayout layout,
    const VkDeviceSize *descriptor_sizes)
{
    if (!layout || !descriptor_sizes ||
        (layout->binding_count && !layout->bindings)) return false;
    VkDeviceSize total = 0;
    for (uint32_t i = 0; i < layout->binding_count; ++i) {
        const auto &binding = layout->bindings[i];
        if (!valid_core_descriptor_type(binding.descriptorType)) return false;
        const VkDeviceSize element_size = binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER
            ? osvgpu_sampler_descriptor_size : descriptor_sizes[binding.descriptorType];
        if (!element_size || (binding.descriptorCount &&
            element_size > (UINT64_MAX - total) / binding.descriptorCount))
            return false;
        total += element_size * binding.descriptorCount;
    }
    VkDeviceSize *offsets = nullptr;
    if (layout->binding_count) {
        offsets = allocate_vulkan_array<VkDeviceSize>(
            layout->allocator.pfnAllocation ? &layout->allocator : nullptr,
            layout->binding_count);
        if (!offsets) return false;
    }
    VkDeviceSize cursor = 0;
    for (uint32_t i = 0; i < layout->binding_count; ++i) {
        offsets[i] = cursor;
        cursor += (layout->bindings[i].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER
            ? osvgpu_sampler_descriptor_size : descriptor_sizes[layout->bindings[i].descriptorType]) *
            layout->bindings[i].descriptorCount;
    }
    free_vulkan_array(layout->descriptor_buffer_binding_offsets,
        layout->allocator);
    layout->descriptor_buffer_binding_offsets = offsets;
    layout->descriptor_buffer_size = total;
    return true;
}

// Private controlled-address registry for recorder qualification only. These
// opaque tokens are never advertised as VkDeviceAddress values or used as host
// pointers; the later encoder/address implementation must replace this source.
static VkDeviceAddress descriptor_buffer_fixture_address(VkDevice device,
    VkBuffer_T *buffer)
{
    if (!device || !buffer || buffer->owner != device || !buffer->live ||
        buffer->destroy_requested || !buffer->memory || buffer->memory->freed ||
        !(buffer->usage & VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT))
        return 0;
    if (!buffer->device_address) {
        if (!device->next_fixture_buffer_address)
            device->next_fixture_buffer_address = UINT64_C(0x100000000);
        constexpr VkDeviceAddress alignment = 256;
        const VkDeviceAddress next = device->next_fixture_buffer_address;
        if (!next || next > UINT64_MAX - (alignment - 1)) return 0;
        const VkDeviceAddress aligned = (next + alignment - 1) & ~(alignment - 1);
        if (buffer->size > UINT64_MAX - aligned) return 0;
        buffer->device_address = aligned;
        device->next_fixture_buffer_address = aligned + buffer->size;
    }
    return buffer->device_address;
}

static VkDeviceAddress descriptor_buffer_fixture_lookup(VkDevice device, VkBuffer_T *buffer)
{
    if (!buffer || buffer->owner != device || !buffer->live ||
        buffer->destroy_requested || !buffer->memory || buffer->memory->freed ||
        !(buffer->usage & VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT))
        return 0;
    return buffer->device_address;
}

static bool descriptor_buffer_recording_dependencies_live(VkDevice device,
    VkCommandBuffer command_buffer)
{
    VkRecordedCommand *latest_bind = nullptr;
    for (auto command = command_buffer ? command_buffer->commands : nullptr;
        command; command = command->next) {
        if (command->type == osvgpu_recorded_command_type::bind_descriptor_buffers)
            latest_bind = command;
        if (command->type == osvgpu_recorded_command_type::set_descriptor_buffer_offsets) {
            const auto layout = find_pipeline_layout(device, command->pipeline_layout);
            if (!layout || layout->generation != command->descriptor_layout_generation ||
                !latest_bind) return false;
            for (uint32_t i = 0; i < command->descriptor_buffer_set_count; ++i) {
                if (command->descriptor_buffer_indices[i] >=
                    latest_bind->descriptor_buffer_binding_count) return false;
                bool found = false;
                const auto address = latest_bind->descriptor_buffer_bindings[
                    command->descriptor_buffer_indices[i]].address;
                for (auto buffer = device->owned_buffers; buffer; buffer = buffer->next)
                    if (buffer->live && !buffer->destroy_requested && buffer->memory &&
                        !buffer->memory->freed &&
                        descriptor_buffer_fixture_lookup(device, buffer) == address)
                        found = true;
                if (!found) return false;
            }
        }
    }
    return true;
}

static VKAPI_ATTR void VKAPI_CALL cmd_bind_descriptor_buffers_ext(
    VkCommandBuffer command_buffer, uint32_t buffer_count,
    const VkDescriptorBufferBindingInfoEXT *binding_infos)
{
    if (!command_buffer_recording(command_buffer)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    if (!buffer_count || buffer_count > 4 || !binding_infos) {
        command_buffer->bad_command = true;
        return;
    }
    VkDescriptorBufferBindingInfoEXT snapshot[4]{};
    bool valid = true;
    AcquireSRWLockShared(&command_buffer->owner->sync_lock);
    for (uint32_t i = 0; valid && i < buffer_count; ++i) {
        const auto &info = binding_infos[i];
        VkBuffer candidate = VK_NULL_HANDLE;
        for (auto item = command_buffer->owner->owned_buffers; item; item = item->next) {
            if (descriptor_buffer_fixture_lookup(command_buffer->owner, item) ==
                info.address && info.address) {
                candidate = item;
                break;
            }
        }
        valid = info.sType == VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT &&
            !info.pNext && info.usage &&
            !(info.usage & ~(VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT |
                VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT)) && candidate;
        if (valid) {
            const auto required_usage = info.usage &
                (VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT |
                 VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT);
            valid = (candidate->usage & required_usage) == required_usage;
        }
        if (valid) snapshot[i] = info;
    }
    ReleaseSRWLockShared(&command_buffer->owner->sync_lock);
    if (!valid) {
        command_buffer->bad_command = true;
        return;
    }
    auto *command = fixture_fail_descriptor_allocation() ? nullptr :
        allocate_recorded_command(command_buffer,
            osvgpu_recorded_command_type::bind_descriptor_buffers);
    if (!command && !command_buffer->bad_command) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (!command) return;
    command->descriptor_buffer_bindings = static_cast<VkDescriptorBufferBindingInfoEXT *>(
        fixture_fail_descriptor_allocation() ? nullptr : allocate_command_storage(command_buffer->pool,
            static_cast<size_t>(buffer_count) * sizeof(*snapshot),
            alignof(VkDescriptorBufferBindingInfoEXT)));
    if (!command->descriptor_buffer_bindings) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        // Remove the partially allocated record and all storage allocated by
        // this operation, preserving the command stream that preceded it.
        auto **link = &command_buffer->commands;
        while (*link && *link != command) link = &(*link)->next;
        if (*link == command) *link = command->next;
        free_command_storage(command_buffer->pool, command->descriptor_buffer_bindings);
        command->~VkRecordedCommand();
        free_command_storage(command_buffer->pool, command);
        return;
    }
    std::memcpy(command->descriptor_buffer_bindings, snapshot,
        static_cast<size_t>(buffer_count) * sizeof(*snapshot));
    command->descriptor_buffer_binding_count = buffer_count;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_descriptor_buffer_offsets_ext(
    VkCommandBuffer command_buffer, VkPipelineBindPoint bind_point,
    VkPipelineLayout pipeline_layout, uint32_t first_set, uint32_t set_count,
    const uint32_t *buffer_indices, const VkDeviceSize *offsets)
{
    if (!command_buffer_recording(command_buffer)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    if ((bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS &&
         bind_point != VK_PIPELINE_BIND_POINT_COMPUTE) || !pipeline_layout ||
        !set_count || set_count > 4 || !buffer_indices || !offsets) {
        command_buffer->bad_command = true;
        return;
    }
    bool valid = true;
    uint64_t layout_generation = 0;
    AcquireSRWLockShared(&command_buffer->owner->sync_lock);
    VkPipelineLayout found = find_pipeline_layout(command_buffer->owner, pipeline_layout);
    valid = found && first_set <= found->set_layout_count &&
        set_count <= found->set_layout_count - first_set;
    if (valid) layout_generation = found->generation;
    VkRecordedCommand *last_bind = nullptr;
    for (auto item = command_buffer->commands; item; item = item->next)
        if (item->type == osvgpu_recorded_command_type::bind_descriptor_buffers)
            last_bind = item;
    valid = valid && last_bind;
    for (uint32_t i = 0; valid && i < set_count; ++i) {
        const uint32_t index = buffer_indices[i];
            valid = index < last_bind->descriptor_buffer_binding_count &&
            (offsets[i] & 255u) == 0;
        VkBuffer_T *buffer = nullptr;
        if (valid) {
            const auto address = last_bind->descriptor_buffer_bindings[index].address;
            for (auto item = command_buffer->owner->owned_buffers; item; item = item->next)
                if (descriptor_buffer_fixture_lookup(command_buffer->owner, item) == address) {
                    buffer = item;
                    break;
                }
            // The pipeline layout owns immutable copied layout metadata; the
            // fixture validates bounds using that set's descriptor footprint.
            const auto &set = found->set_layouts[first_set + i];
            VkDeviceSize needed = 0;
            if (!set.descriptor_buffer_binding_offsets) valid = false;
            else needed = set.descriptor_buffer_size;
            valid = valid && buffer && buffer->live && !buffer->destroy_requested &&
                buffer->memory && !buffer->memory->freed && offsets[i] <= buffer->size &&
                needed <= buffer->size - offsets[i];
        }
    }
    ReleaseSRWLockShared(&command_buffer->owner->sync_lock);
    if (!valid) {
        command_buffer->bad_command = true;
        return;
    }
    auto *command = fixture_fail_descriptor_allocation() ? nullptr :
        allocate_recorded_command(command_buffer,
            osvgpu_recorded_command_type::set_descriptor_buffer_offsets);
    if (!command && !command_buffer->bad_command) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (!command) return;
    command->descriptor_buffer_indices = static_cast<uint32_t *>(fixture_fail_descriptor_allocation() ? nullptr : allocate_command_storage(
        command_buffer->pool, static_cast<size_t>(set_count) * sizeof(uint32_t),
        alignof(uint32_t)));
    command->descriptor_buffer_offsets = static_cast<VkDeviceSize *>(fixture_fail_descriptor_allocation() ? nullptr : allocate_command_storage(
        command_buffer->pool, static_cast<size_t>(set_count) * sizeof(VkDeviceSize),
        alignof(VkDeviceSize)));
    if (!command->descriptor_buffer_indices || !command->descriptor_buffer_offsets) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        auto **link = &command_buffer->commands;
        while (*link && *link != command) link = &(*link)->next;
        if (*link == command) *link = command->next;
        free_command_storage(command_buffer->pool, command->descriptor_buffer_indices);
        free_command_storage(command_buffer->pool, command->descriptor_buffer_offsets);
        command->~VkRecordedCommand();
        free_command_storage(command_buffer->pool, command);
        return;
    }
    std::memcpy(command->descriptor_buffer_indices, buffer_indices,
        static_cast<size_t>(set_count) * sizeof(uint32_t));
    std::memcpy(command->descriptor_buffer_offsets, offsets,
        static_cast<size_t>(set_count) * sizeof(VkDeviceSize));
    command->bind_point = bind_point;
    command->pipeline_layout = pipeline_layout;
    command->descriptor_layout_generation = layout_generation;
    command->first_descriptor_buffer_set = first_set;
    command->descriptor_buffer_set_count = set_count;
}
#endif

struct osvgpu_descriptor_layout_snapshot {
    VkDescriptorSetLayoutCreateFlags flags;
    uint32_t binding_count;
    VkDescriptorSetLayoutBinding *bindings;
#ifdef OSVGPU_WDDM_FIXTURE
    VkDeviceSize descriptor_buffer_size;
    VkDeviceSize *descriptor_buffer_binding_offsets;
#endif
};

struct osvgpu_descriptor_layout_snapshots {
    osvgpu_descriptor_layout_snapshot sets[4];
    ~osvgpu_descriptor_layout_snapshots()
    {
        for (auto &set : sets) {
            std::free(set.bindings);
#ifdef OSVGPU_WDDM_FIXTURE
            std::free(set.descriptor_buffer_binding_offsets);
#endif
        }
    }
};

// The one chained structure accepted: binding flags that are all zero, which a
// 1.2 device must take without any descriptor-indexing feature. Only the
// recording fixture reports such a version.
static bool descriptor_set_layout_chain_supported(VkDevice device,
    const VkDescriptorSetLayoutCreateInfo &info)
{
    if (!info.pNext) return true;
    const auto *flags =
        static_cast<const VkDescriptorSetLayoutBindingFlagsCreateInfo *>(info.pNext);
    if (!device_has_core12_structures(device) || flags->sType !=
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO ||
        flags->pNext ||
        (flags->bindingCount && (flags->bindingCount != info.bindingCount ||
            !flags->pBindingFlags)))
        return false;
    for (uint32_t i = 0; i < flags->bindingCount; ++i)
        if (flags->pBindingFlags[i]) return false;
    return true;
}

// Keep query support and creation decisions in lockstep. This validation is
// intentionally side-effect free: callers can query a candidate without
// allocating an object or claiming ownership of it.
static bool descriptor_set_layout_info_supported(VkDevice device,
    const VkDescriptorSetLayoutCreateInfo *info)
{
    if (!info || info->sType != VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO ||
        !descriptor_set_layout_chain_supported(device, *info) ||
        (info->bindingCount && !info->pBindings))
        return false;
    // descriptor_set_layout_enabled_on() refuses the push bit where the
    // device may not push.
    VkDescriptorSetLayoutCreateFlags supported_flags =
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    // Core since 1.2. While no binding asks for update-after-bind (no binding
    // flag is accepted), it needs no feature and only selects the pool class.
    if (device_has_core12_structures(device))
        supported_flags |= VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    if (info->flags & ~supported_flags) return false;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    const uint64_t input_limit = device ? graphics_input_attachment_limit(device->physical) : 0;
    uint64_t input_total = 0;
#endif
    uint32_t push_total = 0;
    for (uint32_t i = 0; i < info->bindingCount; ++i) {
        const auto &binding = info->pBindings[i];
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (input_limit && binding.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) {
            input_total += binding.descriptorCount;
            if (input_total > input_limit) return false;
        }
#endif
        if (info->flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) {
            if (binding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                binding.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ||
                binding.descriptorCount > osvgpu_max_push_descriptors - push_total)
                return false;
            push_total += binding.descriptorCount;
        }
        if (!valid_core_descriptor_type(binding.descriptorType) ||
            (binding.descriptorCount && !valid_core_shader_stages(binding.stageFlags)) ||
            (binding.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT &&
             binding.descriptorCount && binding.stageFlags &&
             binding.stageFlags != VK_SHADER_STAGE_FRAGMENT_BIT))
            return false;
        for (uint32_t j = 0; j < i; ++j)
            if (info->pBindings[j].binding == binding.binding) return false;
    }
    return immutable_samplers_valid(device, *info);
}

// VUID-VkDescriptorSetLayoutCreateInfo-flags-10354
static bool descriptor_set_layout_enabled_on(VkDevice device,
    const VkDescriptorSetLayoutCreateInfo *info)
{
    return !info || !(info->flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) ||
        !device || device_allows_push_descriptors(device);
}

static VKAPI_ATTR void VKAPI_CALL get_descriptor_set_layout_support(
    VkDevice device, const VkDescriptorSetLayoutCreateInfo *info,
    VkDescriptorSetLayoutSupport *support)
{
    if (!support || support->sType != VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT)
        return;
    support->supported = descriptor_set_layout_info_supported(device, info) &&
        descriptor_set_layout_enabled_on(device, info) ? VK_TRUE : VK_FALSE;
    // Variable descriptor counts are not offered.
    for (auto *chain = static_cast<VkBaseOutStructure *>(support->pNext); chain;
         chain = chain->pNext)
        if (chain->sType ==
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT)
            reinterpret_cast<VkDescriptorSetVariableDescriptorCountLayoutSupport *>(chain)
                ->maxVariableDescriptorCount = 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_descriptor_set_layout(VkDevice device,
    const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkDescriptorSetLayout *out)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !layout_allocator_valid(allocator) ||
        !descriptor_set_layout_info_supported(device, info))
        return VK_ERROR_VALIDATION_FAILED;
    if (!descriptor_set_layout_enabled_on(device, info))
        return VK_ERROR_FEATURE_NOT_PRESENT;

    const VkAllocationCallbacks effective_allocator =
        effective_pipeline_cache_allocator(device, allocator);
    const VkAllocationCallbacks *layout_allocator = effective_allocator.pfnAllocation
        ? &effective_allocator : nullptr;
    auto *layout = allocate_vulkan_object<VkDescriptorSetLayout_T>(layout_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!layout) return VK_ERROR_OUT_OF_HOST_MEMORY;
    layout->allocator = effective_allocator;
    layout->has_explicit_allocator = allocator != nullptr;
    if (info->bindingCount) {
        layout->bindings = allocate_vulkan_array<VkDescriptorSetLayoutBinding>(
            layout_allocator,
            descriptor_binding_storage_units(info->pBindings, info->bindingCount));
        if (!layout->bindings) {
            release_descriptor_set_layout(layout, layout->allocator);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        copy_descriptor_bindings(layout->bindings, info->pBindings, info->bindingCount);
        std::sort(layout->bindings, layout->bindings + info->bindingCount,
            [](const auto &left, const auto &right) {
                return left.binding < right.binding;
            });
    }
    layout->owner = device;
    layout->flags = info->flags;
    layout->binding_count = info->bindingCount;
    AcquireSRWLockExclusive(&device->sync_lock);
    layout->next = device->descriptor_set_layouts;
    device->descriptor_set_layouts = layout;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = layout;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_descriptor_set_layout(VkDevice device,
    VkDescriptorSetLayout layout, const VkAllocationCallbacks *allocator)
{
    if (!device || !layout) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDescriptorSetLayout found = find_descriptor_set_layout(device, layout);
    if (!found || !layout_destroy_allocator_valid(found->has_explicit_allocator,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->descriptor_set_layouts;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    found->next = nullptr;
    const VkAllocationCallbacks destroy_allocator = allocator ? *allocator : found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    private_data_forget(device, VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT,
        debug_utils_handle_key(found));
    release_descriptor_set_layout(found, destroy_allocator);
}

[[maybe_unused]] static VKAPI_ATTR VkResult VKAPI_CALL create_descriptor_update_template(
    VkDevice device, const VkDescriptorUpdateTemplateCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkDescriptorUpdateTemplate *out)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType !=
            VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO ||
        info->pNext || info->flags ||
        (info->descriptorUpdateEntryCount && !info->pDescriptorUpdateEntries) ||
        !layout_allocator_valid(allocator))
        return VK_ERROR_VALIDATION_FAILED;
    // VUID-VkDescriptorUpdateTemplateCreateInfo-templateType-10355
    if (info->templateType == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR &&
        !device_allows_push_descriptors(device))
        return VK_ERROR_FEATURE_NOT_PRESENT;

    AcquireSRWLockShared(&device->sync_lock);
    VkDescriptorSetLayoutBinding *template_bindings = nullptr;
    uint32_t template_binding_count = 0;
    VkPipelineLayout template_pipeline_layout = VK_NULL_HANDLE;
    bool is_push_template = false;
    uint64_t template_layout_generation = 0;
    bool valid = false;
    if (info->templateType == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET &&
        info->descriptorSetLayout) {
        VkDescriptorSetLayout layout = find_descriptor_set_layout(device,
            info->descriptorSetLayout);
        valid = layout != nullptr;
        if (layout) {
            template_bindings = layout->bindings;
            template_binding_count = layout->binding_count;
        }
    }
    else if (info->templateType == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR &&
        (info->pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS ||
         info->pipelineBindPoint == VK_PIPELINE_BIND_POINT_COMPUTE)) {
        template_pipeline_layout = find_pipeline_layout(device, info->pipelineLayout);
        valid = template_pipeline_layout && info->set < template_pipeline_layout->set_layout_count &&
            (template_pipeline_layout->set_layouts[info->set].flags &
                VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
        if (valid) {
            auto &set_layout = template_pipeline_layout->set_layouts[info->set];
            template_bindings = set_layout.bindings;
            template_binding_count = set_layout.binding_count;
            is_push_template = true;
            template_layout_generation = template_pipeline_layout->generation;
        }
    }
    for (uint32_t i = 0; valid && i < info->descriptorUpdateEntryCount; ++i) {
        const auto &entry = info->pDescriptorUpdateEntries[i];
        uint32_t binding = 0, element = 0;
        valid = entry.descriptorCount &&
            valid_core_descriptor_type(entry.descriptorType) &&
            (!is_push_template ||
                (entry.descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC &&
                 entry.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)) &&
            descriptor_range_binding(template_bindings, template_binding_count,
                entry.dstBinding, entry.dstArrayElement, entry.descriptorCount - 1,
                entry.descriptorType, binding, element);
        const size_t stride = entry.stride;
        valid = valid && (entry.descriptorCount <= 1 ||
            stride <= (SIZE_MAX - entry.offset) / (entry.descriptorCount - 1));
    }
    ReleaseSRWLockShared(&device->sync_lock);
    if (!valid) return VK_ERROR_VALIDATION_FAILED;

    const VkAllocationCallbacks effective = effective_pipeline_cache_allocator(device,
        allocator);
    const VkAllocationCallbacks *object_allocator = effective.pfnAllocation ? &effective : nullptr;
    auto *handle = allocate_vulkan_object<VkDescriptorUpdateTemplate_T>(object_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!handle) return VK_ERROR_OUT_OF_HOST_MEMORY;
    handle->owner = device;
    handle->entry_count = info->descriptorUpdateEntryCount;
    handle->template_type = info->templateType;
    handle->pipeline_bind_point = is_push_template ? info->pipelineBindPoint :
        VK_PIPELINE_BIND_POINT_MAX_ENUM;
    handle->pipeline_layout = VK_NULL_HANDLE;
    handle->set = is_push_template ? info->set : 0;
    handle->allocator = effective;
    handle->has_explicit_allocator = allocator != nullptr;
    if (handle->entry_count) {
        handle->entries = allocate_vulkan_array<VkDescriptorUpdateTemplateEntry>(
            object_allocator, handle->entry_count);
        if (!handle->entries) {
            release_descriptor_update_template(handle, handle->allocator);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        std::memcpy(handle->entries, info->pDescriptorUpdateEntries,
            sizeof(*handle->entries) * handle->entry_count);
    }
    AcquireSRWLockExclusive(&device->sync_lock);
    // Revalidate the layout under the mutation lock before publishing the object.
    const bool still_valid = is_push_template ?
        find_pipeline_layout(device, info->pipelineLayout) == template_pipeline_layout &&
            template_pipeline_layout->generation == template_layout_generation :
        find_descriptor_set_layout(device, info->descriptorSetLayout) != nullptr;
    if (!still_valid) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        release_descriptor_update_template(handle, handle->allocator);
        return VK_ERROR_VALIDATION_FAILED;
    }
    if (is_push_template) {
        auto *copy = allocate_vulkan_object<VkPipelineLayout_T>(object_allocator,
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
        bool copy_complete = true;
        if (copy) {
            handle->pipeline_layout = copy;
            copy->set_layout_count = template_pipeline_layout->set_layout_count;
            copy->push_constant_range_count = template_pipeline_layout->push_constant_range_count;
            if (copy->set_layout_count) {
                copy->set_layouts = allocate_vulkan_array<osvgpu_pipeline_set_layout>(
                    object_allocator, copy->set_layout_count);
                if (copy->set_layouts) {
                    std::memset(copy->set_layouts, 0,
                        sizeof(*copy->set_layouts) * copy->set_layout_count);
                    for (uint32_t i = 0; i < copy->set_layout_count; ++i) {
                const auto &source = template_pipeline_layout->set_layouts[i];
                        auto &dest = copy->set_layouts[i];
                        dest.flags = source.flags;
                        dest.binding_count = source.binding_count;
#ifdef OSVGPU_WDDM_FIXTURE
                        dest.descriptor_buffer_size = source.descriptor_buffer_size;
                        if (source.descriptor_buffer_binding_offsets && dest.binding_count) {
                            dest.descriptor_buffer_binding_offsets =
                                allocate_vulkan_array<VkDeviceSize>(object_allocator,
                                    dest.binding_count);
                            if (!dest.descriptor_buffer_binding_offsets) {
                                copy_complete = false;
                                break;
                            }
                            std::memcpy(dest.descriptor_buffer_binding_offsets,
                                source.descriptor_buffer_binding_offsets,
                                sizeof(VkDeviceSize) * dest.binding_count);
                        }
#endif
                        if (dest.binding_count) {
                            dest.bindings = allocate_vulkan_array<VkDescriptorSetLayoutBinding>(
                                object_allocator, descriptor_binding_storage_units(
                                    source.bindings, dest.binding_count));
                            if (!dest.bindings) { copy_complete = false; break; }
                            copy_descriptor_bindings(dest.bindings, source.bindings,
                                dest.binding_count);
                        }
                    }
                }
            }
            if (copy->push_constant_range_count) {
                copy->push_constant_ranges = allocate_vulkan_array<VkPushConstantRange>(
                    object_allocator, copy->push_constant_range_count);
                if (copy->push_constant_ranges)
                    std::memcpy(copy->push_constant_ranges,
                        template_pipeline_layout->push_constant_ranges,
                        sizeof(*copy->push_constant_ranges) * copy->push_constant_range_count);
            }
        }
        bool complete = copy && copy_complete && (!copy->set_layout_count || copy->set_layouts) &&
            (!copy->push_constant_range_count || copy->push_constant_ranges);
        for (uint32_t i = 0; complete && i < copy->set_layout_count; ++i)
            complete = copy->set_layouts[i].binding_count == 0 ||
                copy->set_layouts[i].bindings != nullptr;
        if (!complete) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            release_descriptor_update_template(handle, handle->allocator);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    handle->next = device->descriptor_update_templates;
    device->descriptor_update_templates = handle;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = handle;
    return VK_SUCCESS;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL destroy_descriptor_update_template(
    VkDevice device, VkDescriptorUpdateTemplate handle,
    const VkAllocationCallbacks *allocator)
{
    if (!device || !handle) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->descriptor_update_templates;
    while (*link && *link != handle) link = &(*link)->next;
    if (!*link || !layout_destroy_allocator_valid(handle->has_explicit_allocator,
        allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    *link = handle->next;
    handle->next = nullptr;
    ReleaseSRWLockExclusive(&device->sync_lock);
    private_data_forget(device, VK_OBJECT_TYPE_DESCRIPTOR_UPDATE_TEMPLATE,
        debug_utils_handle_key(handle));
    release_descriptor_update_template(handle, handle->allocator);
}

static VKAPI_ATTR void VKAPI_CALL update_descriptor_set_with_template(
    VkDevice device, VkDescriptorSet set, VkDescriptorUpdateTemplate handle,
    const void *data)
{
    if (!device || !set || !handle) return;

    VkDescriptorUpdateTemplateEntry *entries = nullptr;
    VkDescriptorSetLayoutBinding *set_bindings = nullptr;
    uint32_t set_binding_count = 0;
    uint32_t entry_count = 0;
    uint64_t descriptor_count = 0;
    AcquireSRWLockShared(&device->sync_lock);
    VkDescriptorSet live_set = nullptr;
    for (VkDescriptorPool pool = device->descriptor_pools; pool && !live_set;
         pool = pool->next)
        live_set = find_descriptor_set(pool, set);
    VkDescriptorUpdateTemplate found = nullptr;
    for (auto item = device->descriptor_update_templates; item; item = item->next)
        if (item == handle) { found = item; break; }
    bool valid = live_set && live_set->owner == device && found && found->owner == device &&
        found->template_type == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    if (valid) {
        entry_count = found->entry_count;
        set_binding_count = live_set->binding_count;
        if (set_binding_count) {
            if (set_binding_count > SIZE_MAX / sizeof(*set_bindings)) valid = false;
            else {
                set_bindings = static_cast<VkDescriptorSetLayoutBinding *>(
                    std::malloc(sizeof(*set_bindings) * set_binding_count));
                if (!set_bindings) valid = false;
                // Shallow: the decoder only asks whether a binding has
                // immutable samplers and never follows the pointer.
                else std::memcpy(set_bindings, live_set->bindings,
                    sizeof(*set_bindings) * set_binding_count);
            }
        }
        for (uint32_t i = 0; i < entry_count; ++i) {
            const auto &entry = found->entries[i];
            if (entry.descriptorCount > UINT64_MAX - descriptor_count) {
                valid = false;
                break;
            }
            descriptor_count += entry.descriptorCount;
        }
        if (valid && entry_count) {
            if (entry_count > SIZE_MAX / sizeof(*entries)) valid = false;
            else {
                entries = static_cast<VkDescriptorUpdateTemplateEntry *>(
                    std::malloc(sizeof(*entries) * entry_count));
                if (!entries) valid = false;
                else std::memcpy(entries, found->entries, sizeof(*entries) * entry_count);
            }
        }
    }
    ReleaseSRWLockShared(&device->sync_lock);
    if (!valid || (descriptor_count && !data) ||
        descriptor_count > SIZE_MAX / sizeof(VkWriteDescriptorSet) ||
        descriptor_count > UINT32_MAX) {
        std::free(entries);
        std::free(set_bindings);
        return;
    }

    VkWriteDescriptorSet *writes = nullptr;
    uint32_t write_count = 0;
    valid = decode_descriptor_template(entries, entry_count, set_bindings,
        set_binding_count, data, set, &writes, &write_count);
    if (valid) update_descriptor_sets(device, write_count, writes, 0, nullptr);
    std::free(writes);
    std::free(entries);
    std::free(set_bindings);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_pipeline_layout(VkDevice device,
    const VkPipelineLayoutCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkPipelineLayout *out)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO ||
        info->pNext || !layout_allocator_valid(allocator) ||
        (info->setLayoutCount && !info->pSetLayouts) ||
        (info->pushConstantRangeCount && !info->pPushConstantRanges))
        return VK_ERROR_VALIDATION_FAILED;
    if (info->flags || info->setLayoutCount > 4 ||
        info->pushConstantRangeCount > osvgpu_max_push_ranges)
        return VK_ERROR_VALIDATION_FAILED;
    osvgpu_descriptor_layout_snapshots snapshots{};
    AcquireSRWLockShared(&device->sync_lock);
    for (uint32_t i = 0; i < info->setLayoutCount; ++i) {
        VkDescriptorSetLayout source = info->pSetLayouts[i];
        if (!source) continue;
        source = find_descriptor_set_layout(device, source);
        if (!source) {
            ReleaseSRWLockShared(&device->sync_lock);
            return VK_ERROR_VALIDATION_FAILED;
        }
        auto &snapshot = snapshots.sets[i];
        snapshot.flags = source->flags;
#ifdef OSVGPU_WDDM_FIXTURE
        snapshot.descriptor_buffer_size = source->descriptor_buffer_size;
        if (source->descriptor_buffer_binding_offsets && source->binding_count) {
            snapshot.descriptor_buffer_binding_offsets = static_cast<VkDeviceSize *>(
                std::malloc(sizeof(VkDeviceSize) * source->binding_count));
            if (!snapshot.descriptor_buffer_binding_offsets) {
                ReleaseSRWLockShared(&device->sync_lock);
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            std::memcpy(snapshot.descriptor_buffer_binding_offsets,
                source->descriptor_buffer_binding_offsets,
                sizeof(VkDeviceSize) * source->binding_count);
        }
#endif
        snapshot.binding_count = source->binding_count;
        if (snapshot.binding_count) {
            snapshot.bindings = static_cast<VkDescriptorSetLayoutBinding *>(
                std::malloc(sizeof(*snapshot.bindings) * descriptor_binding_storage_units(
                    source->bindings, snapshot.binding_count)));
            if (!snapshot.bindings) {
                ReleaseSRWLockShared(&device->sync_lock);
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            copy_descriptor_bindings(snapshot.bindings, source->bindings,
                snapshot.binding_count);
        }
    }
    ReleaseSRWLockShared(&device->sync_lock);
    uint64_t descriptors_per_stage[6]{};
    uint64_t descriptor_buckets[8]{};
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    const uint64_t input_limit = graphics_input_attachment_limit(device->physical);
#endif
    // A device with the sampled path holds samplers and sampled images to the
    // limits it reports.
    const bool sampled_limits = sampled_enabled(device);
    uint64_t samplers_per_stage[6]{};
    uint64_t images_per_stage[6]{};
    const VkShaderStageFlags core_stages[] = {
        VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT
    };
    VkShaderStageFlags used_push_constant_stages = 0;
    for (uint32_t i = 0; i < info->pushConstantRangeCount; ++i) {
        const auto &range = info->pPushConstantRanges[i];
        if (!range.stageFlags || !valid_core_shader_stages(range.stageFlags) ||
            !range.size || (range.offset & 3u) || (range.size & 3u) ||
            range.offset > 128 || range.size > 128 - range.offset)
            return VK_ERROR_VALIDATION_FAILED;
        if (range.stageFlags & used_push_constant_stages)
            return VK_ERROR_VALIDATION_FAILED;
        used_push_constant_stages |= range.stageFlags;
    }

    const VkAllocationCallbacks effective_allocator =
        effective_pipeline_cache_allocator(device, allocator);
    const VkAllocationCallbacks *layout_allocator = effective_allocator.pfnAllocation
        ? &effective_allocator : nullptr;
    auto *layout = allocate_vulkan_object<VkPipelineLayout_T>(layout_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!layout) return VK_ERROR_OUT_OF_HOST_MEMORY;
    layout->allocator = effective_allocator;
    layout->has_explicit_allocator = allocator != nullptr;
    layout->set_layout_count = info->setLayoutCount;
    layout->push_constant_range_count = info->pushConstantRangeCount;
    if (info->setLayoutCount) {
        layout->set_layouts = allocate_vulkan_array<osvgpu_pipeline_set_layout>(
            layout_allocator, info->setLayoutCount);
        if (!layout->set_layouts) {
            release_pipeline_layout(layout, layout->allocator);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        std::memset(layout->set_layouts, 0,
            sizeof(*layout->set_layouts) * info->setLayoutCount);
    for (uint32_t i = 0; i < info->setLayoutCount; ++i) {
            const auto &source = snapshots.sets[i];
            if (!info->pSetLayouts[i]) continue;
            auto &copy = layout->set_layouts[i];
            copy.flags = source.flags;
            copy.binding_count = source.binding_count;
#ifdef OSVGPU_WDDM_FIXTURE
            copy.descriptor_buffer_size = source.descriptor_buffer_size;
            if (source.descriptor_buffer_binding_offsets && copy.binding_count) {
                copy.descriptor_buffer_binding_offsets = allocate_vulkan_array<VkDeviceSize>(
                    layout_allocator, copy.binding_count);
                if (!copy.descriptor_buffer_binding_offsets) {
                    release_pipeline_layout(layout, layout->allocator);
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                std::memcpy(copy.descriptor_buffer_binding_offsets,
                    source.descriptor_buffer_binding_offsets,
                    sizeof(VkDeviceSize) * copy.binding_count);
            }
#endif
            for (uint32_t j = 0; j < source.binding_count; ++j) {
                const auto &binding = source.bindings[j];
                const uint64_t count = binding.descriptorCount;
                switch (binding.descriptorType) {
                case VK_DESCRIPTOR_TYPE_SAMPLER:
                    descriptor_buckets[0] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
                    descriptor_buckets[0] += count;
                    descriptor_buckets[1] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
                case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
                    descriptor_buckets[1] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
                case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
                    descriptor_buckets[2] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
                    descriptor_buckets[3] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
                    descriptor_buckets[3] += count;
                    descriptor_buckets[4] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
                    descriptor_buckets[5] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
                    descriptor_buckets[5] += count;
                    descriptor_buckets[6] += count;
                    break;
                case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
                    descriptor_buckets[7] += count;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
                    if (input_limit && descriptor_buckets[7] > input_limit) {
                        release_pipeline_layout(layout, layout->allocator);
                        return VK_ERROR_VALIDATION_FAILED;
                    }
#endif
                    break;
                default:
                    release_pipeline_layout(layout, layout->allocator);
                    return VK_ERROR_VALIDATION_FAILED;
                }
                // Buckets 0 and 1 are samplers and sampled images.
                for (size_t bucket = 0; bucket < 8; ++bucket)
                    if (descriptor_buckets[bucket] > (sampled_limits && bucket < 2 ?
                            osvgpu_max_set_sampled_descriptors : 64u)) {
                        release_pipeline_layout(layout, layout->allocator);
                        return VK_ERROR_VALIDATION_FAILED;
                    }
                for (size_t stage = 0; sampled_limits && stage < 6; ++stage) {
                    if (!(binding.stageFlags & core_stages[stage])) continue;
                    const bool combined = binding.descriptorType ==
                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    if (combined || binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER)
                        samplers_per_stage[stage] += count;
                    if (combined || binding.descriptorType ==
                            VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                        binding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
                        images_per_stage[stage] += count;
                    if (samplers_per_stage[stage] > OSVGPU_SPIRV_SAMPLED_SAMPLERS ||
                        images_per_stage[stage] > OSVGPU_SPIRV_SAMPLED_TEXTURES) {
                        release_pipeline_layout(layout, layout->allocator);
                        return VK_ERROR_VALIDATION_FAILED;
                    }
                }
                for (size_t stage = 0; binding.descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER &&
                     stage < 6; ++stage)
                    if (binding.stageFlags & core_stages[stage]) {
                        descriptors_per_stage[stage] += binding.descriptorCount;
                        if (descriptors_per_stage[stage] > 64) {
                            release_pipeline_layout(layout, layout->allocator);
                            return VK_ERROR_VALIDATION_FAILED;
                        }
                    }
            }
            if (copy.binding_count) {
                copy.bindings = allocate_vulkan_array<VkDescriptorSetLayoutBinding>(
                    layout_allocator, descriptor_binding_storage_units(
                        source.bindings, copy.binding_count));
                if (!copy.bindings) {
                    release_pipeline_layout(layout, layout->allocator);
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                copy_descriptor_bindings(copy.bindings, source.bindings,
                    copy.binding_count);
            }
        }
    }
    uint32_t push_descriptor_sets = 0;
    for (uint32_t i = 0; i < info->setLayoutCount; ++i) {
        if (!(layout->set_layouts[i].flags &
                VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT)) continue;
        ++push_descriptor_sets;
        for (uint32_t j = 0; j < layout->set_layouts[i].binding_count; ++j) {
            const auto type = layout->set_layouts[i].bindings[j].descriptorType;
            if (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) {
                release_pipeline_layout(layout, layout->allocator);
                return VK_ERROR_VALIDATION_FAILED;
            }
        }
    }
    if (push_descriptor_sets > 1) {
        release_pipeline_layout(layout, layout->allocator);
        return VK_ERROR_VALIDATION_FAILED;
    }
    if (info->pushConstantRangeCount) {
        layout->push_constant_ranges = allocate_vulkan_array<VkPushConstantRange>(
            layout_allocator, info->pushConstantRangeCount);
        if (!layout->push_constant_ranges) {
            release_pipeline_layout(layout, layout->allocator);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        std::memcpy(layout->push_constant_ranges, info->pPushConstantRanges,
            sizeof(*layout->push_constant_ranges) * info->pushConstantRangeCount);
    }
    layout->owner = device;
    layout->flags = info->flags;
    AcquireSRWLockExclusive(&device->sync_lock);
    layout->generation = ++device->descriptor_generation;
    layout->next = device->pipeline_layouts;
    device->pipeline_layouts = layout;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = layout;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_pipeline_layout(VkDevice device,
    VkPipelineLayout layout, const VkAllocationCallbacks *allocator)
{
    if (!device || !layout) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkPipelineLayout found = find_pipeline_layout(device, layout);
    if (!found || !layout_destroy_allocator_valid(found->has_explicit_allocator,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->pipeline_layouts;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    found->next = nullptr;
    const VkAllocationCallbacks destroy_allocator = allocator ? *allocator : found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    private_data_forget(device, VK_OBJECT_TYPE_PIPELINE_LAYOUT,
        debug_utils_handle_key(found));
    release_pipeline_layout(found, destroy_allocator);
}


static VKAPI_ATTR VkResult VKAPI_CALL create_descriptor_pool(VkDevice device,
    const VkDescriptorPoolCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkDescriptorPool *out)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO ||
        info->pNext || !layout_allocator_valid(allocator) || !info->maxSets ||
        (info->poolSizeCount && !info->pPoolSizes) ||
        (info->flags & ~(VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT |
            // Core since 1.2: required to allocate from update-after-bind layouts.
            (device_has_core12_structures(device) ?
                static_cast<VkDescriptorPoolCreateFlags>(
                    VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT) : 0u))))
        return VK_ERROR_VALIDATION_FAILED;
    for (uint32_t i = 0; i < info->poolSizeCount; ++i) {
        size_t index = 0;
        if (!descriptor_type_index(info->pPoolSizes[i].type, index) ||
            !info->pPoolSizes[i].descriptorCount)
            return VK_ERROR_VALIDATION_FAILED;
    }

    const VkAllocationCallbacks effective_allocator =
        effective_pipeline_cache_allocator(device, allocator);
    if (!layout_allocator_valid(effective_allocator.pfnAllocation ?
            &effective_allocator : nullptr))
        return VK_ERROR_VALIDATION_FAILED;
    const VkAllocationCallbacks *pool_allocator = effective_allocator.pfnAllocation
        ? &effective_allocator : nullptr;
    auto *pool = allocate_vulkan_object<VkDescriptorPool_T>(pool_allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!pool) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pool->owner = device;
    pool->allocator = effective_allocator;
    pool->has_explicit_allocator = allocator != nullptr;
    pool->flags = info->flags;
    pool->max_sets = info->maxSets;
    for (uint32_t i = 0; i < info->poolSizeCount; ++i) {
        size_t index = 0;
        (void)descriptor_type_index(info->pPoolSizes[i].type, index);
        pool->capacity[index] += info->pPoolSizes[i].descriptorCount;
    }
    AcquireSRWLockExclusive(&device->sync_lock);
    pool->next = device->descriptor_pools;
    device->descriptor_pools = pool;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = pool;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_descriptor_pool(VkDevice device,
    VkDescriptorPool pool, const VkAllocationCallbacks *allocator)
{
    if (!device || !pool) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDescriptorPool found = find_descriptor_pool(device, pool);
    if (!found || !layout_destroy_allocator_valid(found->has_explicit_allocator,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->descriptor_pools;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    VkDescriptorSet sets = found->sets;
    found->sets = nullptr;
    const VkAllocationCallbacks set_allocator = found->allocator;
    const VkAllocationCallbacks object_allocator = allocator ? *allocator : found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    found->sets = sets;
    private_data_forget(device, VK_OBJECT_TYPE_DESCRIPTOR_POOL,
        debug_utils_handle_key(found));
    release_descriptor_pool(found, set_allocator, object_allocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_descriptor_pool(VkDevice device,
    VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
    if (!device || flags) return VK_ERROR_VALIDATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDescriptorPool found = find_descriptor_pool(device, pool);
    if (!found) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_VALIDATION_FAILED;
    }
    VkDescriptorSet sets = found->sets;
    found->sets = nullptr;
    found->allocated_sets = 0;
    std::memset(found->used, 0, sizeof(found->used));
    const VkAllocationCallbacks set_allocator = found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    release_descriptor_set_list(sets, set_allocator);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL allocate_descriptor_sets(VkDevice device,
    const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *out_sets)
{
    if (!info || !out_sets) return VK_ERROR_VALIDATION_FAILED;
    for (uint32_t i = 0; i < info->descriptorSetCount; ++i)
        out_sets[i] = VK_NULL_HANDLE;
    if (!device || info->sType != VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO ||
        info->pNext || !info->descriptorSetCount || !info->pSetLayouts)
        return VK_ERROR_VALIDATION_FAILED;

    if (info->descriptorSetCount > SIZE_MAX /
        sizeof(osvgpu_descriptor_set_layout_snapshot))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    auto *snapshots = static_cast<osvgpu_descriptor_set_layout_snapshot *>(
        std::calloc(info->descriptorSetCount,
            sizeof(osvgpu_descriptor_set_layout_snapshot)));
    if (!snapshots) return VK_ERROR_OUT_OF_HOST_MEMORY;

    uint64_t requested[osvgpu_descriptor_type_count]{};
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDescriptorPool pool = find_descriptor_pool(device, info->descriptorPool);
    if (!pool) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
        return VK_ERROR_VALIDATION_FAILED;
    }
    for (uint32_t i = 0; i < info->descriptorSetCount; ++i) {
        VkDescriptorSetLayout layout = find_descriptor_set_layout(device,
            info->pSetLayouts[i]);
        auto &snapshot = snapshots[i];
        if (!layout || !descriptor_layout_counts(layout, snapshot.descriptor_counts)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
            return VK_ERROR_VALIDATION_FAILED;
        }
        snapshot.flags = layout->flags;
        if ((snapshot.flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) ||
            // VUID-VkDescriptorSetAllocateInfo-pSetLayouts-03044
            ((snapshot.flags &
                    VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT) &&
                !(pool->flags & VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT))) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
            return VK_ERROR_VALIDATION_FAILED;
        }
        snapshot.binding_count = layout->binding_count;
        if (snapshot.binding_count) {
            snapshot.bindings = static_cast<VkDescriptorSetLayoutBinding *>(
                std::malloc(sizeof(*snapshot.bindings) * descriptor_binding_storage_units(
                    layout->bindings, snapshot.binding_count)));
            if (!snapshot.bindings) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            copy_descriptor_bindings(snapshot.bindings, layout->bindings,
                snapshot.binding_count);
        }
        for (size_t type = 0; type < osvgpu_descriptor_type_count; ++type) {
            if (snapshot.descriptor_counts[type] > UINT64_MAX - requested[type]) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                release_descriptor_layout_snapshots(snapshots,
                    info->descriptorSetCount);
                return VK_ERROR_OUT_OF_POOL_MEMORY;
            }
            requested[type] += snapshot.descriptor_counts[type];
        }
    }
    if (static_cast<uint64_t>(pool->allocated_sets) + info->descriptorSetCount >
        pool->max_sets) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
        return VK_ERROR_OUT_OF_POOL_MEMORY;
    }
    for (size_t type = 0; type < osvgpu_descriptor_type_count; ++type) {
        if (requested[type] > pool->capacity[type] ||
            pool->used[type] > pool->capacity[type] - requested[type]) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
            return VK_ERROR_OUT_OF_POOL_MEMORY;
        }
    }

    const VkAllocationCallbacks set_allocator = pool->allocator;
    const VkAllocationCallbacks *set_allocator_ptr = set_allocator.pfnAllocation
        ? &set_allocator : nullptr;
    // Reserve quotas before invoking application callbacks. Vulkan externally
    // synchronizes calls that access this pool; the reservation also keeps
    // accounting valid while object storage is built without sync_lock.
    pool->allocated_sets += info->descriptorSetCount;
    for (size_t type = 0; type < osvgpu_descriptor_type_count; ++type)
        pool->used[type] += requested[type];
    ReleaseSRWLockExclusive(&device->sync_lock);

    VkDescriptorSet created = nullptr, tail = nullptr;
    VkResult allocation_result = VK_SUCCESS;
    for (uint32_t i = 0; i < info->descriptorSetCount; ++i) {
        const auto &snapshot = snapshots[i];
        auto *set = allocate_vulkan_object<VkDescriptorSet_T>(set_allocator_ptr,
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
        if (!set) {
            allocation_result = VK_ERROR_OUT_OF_HOST_MEMORY;
            break;
        }
        if (snapshot.binding_count) {
            set->bindings = allocate_vulkan_array<VkDescriptorSetLayoutBinding>(
                set_allocator_ptr, descriptor_binding_storage_units(
                    snapshot.bindings, snapshot.binding_count));
            if (!set->bindings) {
                free_vulkan_object(set, set_allocator);
                allocation_result = VK_ERROR_OUT_OF_HOST_MEMORY;
                break;
            }
            copy_descriptor_bindings(set->bindings, snapshot.bindings,
                snapshot.binding_count);
        }
        size_t payload_count = 0;
        for (size_t type = 0; type < osvgpu_descriptor_type_count; ++type) {
            if (snapshot.descriptor_counts[type] > SIZE_MAX - payload_count) {
                allocation_result = VK_ERROR_OUT_OF_HOST_MEMORY;
                break;
            }
            payload_count += static_cast<size_t>(snapshot.descriptor_counts[type]);
        }
        if (allocation_result == VK_SUCCESS && payload_count) {
            set->payloads = allocate_vulkan_array<osvgpu_descriptor_payload>(
                set_allocator_ptr, payload_count);
            if (!set->payloads) allocation_result = VK_ERROR_OUT_OF_HOST_MEMORY;
            else std::memset(set->payloads, 0, payload_count * sizeof(*set->payloads));
        }
        if (allocation_result != VK_SUCCESS) {
            release_descriptor_set(set, set_allocator);
            break;
        }
        set->payload_count = payload_count;
        set->owner = device;
        set->pool = pool;
        set->layout_flags = snapshot.flags;
        set->binding_count = snapshot.binding_count;
        std::memcpy(set->descriptor_counts, snapshot.descriptor_counts,
            sizeof(set->descriptor_counts));
        // Immutable samplers are in the descriptors from the start.
        for (uint32_t b = 0; b < set->binding_count; ++b) {
            const auto &binding = set->bindings[b];
            for (uint32_t e = 0; binding.pImmutableSamplers && e < binding.descriptorCount; ++e) {
                uint64_t index = 0;
                if (descriptor_payload_index(set, binding.binding, e, index))
                    set->payloads[index].image.sampler = binding.pImmutableSamplers[e];
            }
        }
        if (tail) tail->next = set;
        else created = set;
        tail = set;
    }

    if (allocation_result != VK_SUCCESS) {
        release_descriptor_set_list(created, set_allocator);
        AcquireSRWLockExclusive(&device->sync_lock);
        pool->allocated_sets -= info->descriptorSetCount;
        for (size_t type = 0; type < osvgpu_descriptor_type_count; ++type)
            pool->used[type] -= requested[type];
        ReleaseSRWLockExclusive(&device->sync_lock);
        release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
        return allocation_result;
    }

    AcquireSRWLockExclusive(&device->sync_lock);
    for (VkDescriptorSet set = created; set; set = set->next)
        set->generation = ++device->descriptor_generation;
    tail->next = pool->sets;
    pool->sets = created;
    ReleaseSRWLockExclusive(&device->sync_lock);
    VkDescriptorSet set = created;
    for (uint32_t i = 0; i < info->descriptorSetCount; ++i) {
        out_sets[i] = set;
        set = set->next;
    }
    release_descriptor_layout_snapshots(snapshots, info->descriptorSetCount);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL free_descriptor_sets(VkDevice device,
    VkDescriptorPool pool, uint32_t set_count, const VkDescriptorSet *sets)
{
    if (!device || !set_count || !sets) return VK_ERROR_VALIDATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDescriptorPool found = find_descriptor_pool(device, pool);
    if (!found || !(found->flags & VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_VALIDATION_FAILED;
    }
    for (uint32_t i = 0; i < set_count; ++i) {
        if (sets[i] && !find_descriptor_set(found, sets[i])) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_VALIDATION_FAILED;
        }
    }
    VkDescriptorSet released = nullptr, tail = nullptr;
    for (uint32_t i = 0; i < set_count; ++i) {
        VkDescriptorSet set = sets[i];
        if (!set) continue;
        bool duplicate = false;
        for (uint32_t j = 0; j < i; ++j)
            if (sets[j] == set) { duplicate = true; break; }
        if (duplicate) continue;
        auto **link = &found->sets;
        while (*link && *link != set) link = &(*link)->next;
        if (!*link) continue;
        *link = set->next;
        set->next = nullptr;
        if (found->allocated_sets) --found->allocated_sets;
        for (size_t type = 0; type < osvgpu_descriptor_type_count; ++type)
            found->used[type] -= set->descriptor_counts[type];
        if (tail) tail->next = set;
        else released = set;
        tail = set;
    }
    const VkAllocationCallbacks set_allocator = found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    release_descriptor_set_list(released, set_allocator);
    return VK_SUCCESS;
}

// VK_KHR_synchronization2: ATTACHMENT_OPTIMAL and READ_ONLY_OPTIMAL name the
// attachment or the read-only layout of the image's aspect. Barriers and render
// passes keep the specific layout, so layout tracking has one name for each.
static VkImageLayout canonical_layout(const VkDevice_T *device, bool color,
    VkImageLayout layout)
{
    if (!device->synchronization2_feature) return layout;
    if (layout == VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL)
        return color ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL :
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    if (layout == VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL)
        return color ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL :
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    return layout;
}

#include "vulkan/render_pass.inc"
#ifdef OSVGPU_RECORDING_FIXTURE
#include "vulkan/recording_reference_checks.inc"
#endif
#include "vulkan/host_objects.inc"

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" bool osvgpu_vulkan_fixture_copy_descriptor_payload(VkDevice device,
    VkDescriptorSet set, uint32_t binding, uint32_t element, VkDescriptorType *type,
    void *output, size_t *size)
{
    if (!device || !size) return false;
    AcquireSRWLockShared(&device->sync_lock);
    VkDescriptorSet found = nullptr;
    for (VkDescriptorPool pool = device->descriptor_pools; pool && !found; pool = pool->next)
        found = find_descriptor_set(pool, set);
    uint64_t index = 0;
    const VkDescriptorSetLayoutBinding *definition = nullptr;
    if (found) for (uint32_t i = 0; i < found->binding_count; ++i)
        if (found->bindings[i].binding == binding) definition = &found->bindings[i];
    size_t required = 0;
    if (definition) (void)descriptor_payload_type(definition->descriptorType, required);
    if (!found || found->owner != device || !definition || !required ||
        !descriptor_payload_index(found, binding, element, index) ||
        (output && *size < required)) {
        ReleaseSRWLockShared(&device->sync_lock);
        return false;
    }
    if (type) *type = definition->descriptorType;
    if (!output) { *size = required; ReleaseSRWLockShared(&device->sync_lock); return false; }
    const void *payload = nullptr;
    switch (definition->descriptorType) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
        payload = &found->payloads[index].image.sampler; break;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        payload = &found->payloads[index].image; break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        payload = &found->payloads[index].texel_buffer_view; break;
    default:
        payload = &found->payloads[index].buffer; break;
    }
    std::memcpy(output, payload, required);
    *size = required;
    ReleaseSRWLockShared(&device->sync_lock);
    return true;
}

extern "C" bool osvgpu_vulkan_fixture_device_lock_available(VkDevice device)
{
    if (!device || !TryAcquireSRWLockExclusive(&device->sync_lock)) return false;
    ReleaseSRWLockExclusive(&device->sync_lock);
    return true;
}

extern "C" VkResult osvgpu_vulkan_fixture_create_descriptor_update_template(
    VkDevice device, const VkDescriptorUpdateTemplateCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkDescriptorUpdateTemplate *out)
{
    return create_descriptor_update_template(device, info, allocator, out);
}

extern "C" void osvgpu_vulkan_fixture_destroy_descriptor_update_template(
    VkDevice device, VkDescriptorUpdateTemplate handle,
    const VkAllocationCallbacks *allocator)
{
    destroy_descriptor_update_template(device, handle, allocator);
}

extern "C" bool osvgpu_vulkan_fixture_descriptor_update_template_state(
    VkDevice device, VkDescriptorUpdateTemplate handle,
    const VkDescriptorUpdateTemplateEntry *entries, uint32_t count)
{
    if (!device) return false;
    AcquireSRWLockShared(&device->sync_lock);
    bool found = false;
    for (auto item = device->descriptor_update_templates; item; item = item->next) {
        if (item != handle) continue;
        found = item->owner == device && item->entry_count == count &&
            (!count || (entries && std::memcmp(item->entries, entries,
                sizeof(*entries) * count) == 0));
        break;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return found;
}

extern "C" bool osvgpu_vulkan_fixture_pipeline_layout_state(
    VkDevice device, VkPipelineLayout layout, uint32_t expected_sets,
    const VkDescriptorSetLayoutBinding *binding, uint32_t expected_ranges,
    const VkPushConstantRange *range)
{
    if (!device) return false;
    AcquireSRWLockShared(&device->sync_lock);
    VkPipelineLayout found = find_pipeline_layout(device, layout);
    if (!found || found->set_layout_count != expected_sets ||
        found->push_constant_range_count != expected_ranges) {
        ReleaseSRWLockShared(&device->sync_lock);
        return false;
    }
    if (expected_sets && (!binding || found->set_layouts[0].binding_count != 1 ||
        std::memcmp(found->set_layouts[0].bindings, binding, sizeof(*binding)))) {
        ReleaseSRWLockShared(&device->sync_lock);
        return false;
    }
    if (expected_ranges && (!range || std::memcmp(found->push_constant_ranges,
        range, sizeof(*range) * expected_ranges))) {
        ReleaseSRWLockShared(&device->sync_lock);
        return false;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return true;
}
#endif

static bool graphics_enabled(VkDevice device)
{
    return device && device->transfer && device->transfer->backend.spirv_render_pass;
}

static bool buffer_create_chain_supported(const void *next);

static constexpr VkBufferUsageFlags supported_buffer_usage =
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
#ifdef OSVGPU_WDDM_FIXTURE
    | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
      VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT
#endif
#ifdef OSVGPU_RECORDING_FIXTURE
    | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
#endif
    ;

static VKAPI_ATTR VkResult VKAPI_CALL create_buffer(VkDevice device,
    const VkBufferCreateInfo *info, const VkAllocationCallbacks *allocator, VkBuffer *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    VkDeviceSize requirements_size = 0;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO ||
        !buffer_create_chain_supported(info->pNext) || info->flags ||
        !valid_object_allocator(allocator) ||
        info->sharingMode != VK_SHARING_MODE_EXCLUSIVE || !info->usage ||
        (info->usage & ~(supported_buffer_usage | (graphics_enabled(device) ?
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT : 0) |
            (graphics_enabled(device) && device->transfer->backend.spirv_indexed ?
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT : 0) |
            (device->transfer && device->transfer->backend.spirv_graphics_uniform ?
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : 0) | (compute_enabled(device) ?
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : 0) |
            (sampled_enabled(device) ? VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT : 0) |
            osvgpu_draw_buffer_usage(device))))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!round_buffer_requirements(info->size, requirements_size, buffer_capacity(device, info->usage)))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto *buffer = allocate_vulkan_object<VkBuffer_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!buffer) return VK_ERROR_OUT_OF_HOST_MEMORY;
    buffer->owner = device;
    buffer->slot = UINT32_MAX;
    buffer->size = info->size;
    buffer->usage = info->usage;
    buffer->live = true;
    if (allocator) buffer->allocator = *allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    buffer->generation = ++device->descriptor_generation;
    buffer->next = device->owned_buffers;
    device->owned_buffers = buffer;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = buffer;
    return VK_SUCCESS;
}

// A device with the sampled path reads uniform texel buffers: the formats of
// sampled_texel_buffer_format(), 16-byte offsets and up to 65536 texels.
// Without it no format reports a texel-buffer feature in the production profile
// and vkCreateBuffer refuses texel-buffer usage there, so creation only
// succeeds in the fixture (R8). The entry points are core 1.0 and always
// resolve.
static VKAPI_ATTR VkResult VKAPI_CALL create_buffer_view(VkDevice device,
    const VkBufferViewCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkBufferView *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO ||
        !skip_create_info_chain(info->pNext) || info->flags ||
        !valid_pipeline_cache_allocator(allocator) ||
        !info->buffer || info->buffer->owner != device || !info->buffer->live ||
        !info->buffer->memory || info->buffer->memory->freed ||
        !(info->buffer->usage & VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT) ||
        info->offset >= info->buffer->size)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const bool sampled = sampled_enabled(device);
    uint32_t element = 1;
    if (sampled ? !sampled_texel_buffer_format(info->format, element) ||
                (info->offset % OSVGPU_SPIRV_TEXEL_BUFFER_ALIGNMENT) :
            info->format != VK_FORMAT_R8_UNORM || (info->offset & 3u))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkDeviceSize available = info->buffer->size - info->offset;
    // VK_WHOLE_SIZE covers the whole texels that remain.
    const VkDeviceSize range = info->range == VK_WHOLE_SIZE ?
        available / element * element : info->range;
    if (!range || range > available || range % element ||
        range > osvgpu_wddm_max_buffer_bytes ||
        (sampled && range / element > OSVGPU_SPIRV_TEXEL_BUFFER_MAX_ELEMENTS))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    auto *view = allocate_vulkan_object<VkBufferView_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!view) return VK_ERROR_OUT_OF_HOST_MEMORY;
    view->owner = device;
    view->buffer = info->buffer;
    view->format = info->format;
    view->offset = info->offset;
    view->range = range;
    view->live = true;
    if (allocator) view->allocator = *allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->memory_tearing_down || !info->buffer->live ||
        !info->buffer->memory || info->buffer->memory->freed) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        free_vulkan_object(view, view->allocator);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    ++info->buffer->view_refs;
    view->serial = ++device->descriptor_generation;
    view->next = device->buffer_views;
    device->buffer_views = view;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = view;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_buffer_view(VkDevice device,
    VkBufferView view, const VkAllocationCallbacks *allocator)
{
    if (!device || !view || !valid_pipeline_cache_allocator(allocator)) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->buffer_views;
    while (*link && *link != view) link = &(*link)->next;
    if (*link != view || !view->live ||
        (!!view->allocator.pfnAllocation != (allocator != nullptr))) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    *link = view->next;
    view->live = false;
    if (view->buffer && view->buffer->view_refs) --view->buffer->view_refs;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_BUFFER_VIEW,
        debug_utils_handle_key(view));
    free_vulkan_object(view, view->allocator);
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_create_buffer_view(VkDevice device,
    const VkBufferViewCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkBufferView *out)
{ return create_buffer_view(device, info, allocator, out); }

extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_destroy_buffer_view(VkDevice device,
    VkBufferView view, const VkAllocationCallbacks *allocator)
{ destroy_buffer_view(device, view, allocator); }
#endif

static VKAPI_ATTR void VKAPI_CALL get_buffer_memory_requirements(VkDevice device,
    VkBuffer buffer, VkMemoryRequirements *out)
{
    if (!out) return;
    *out = {};
    VkDeviceSize rounded = 0;
    if (!device || !buffer || buffer->owner != device || !buffer->live ||
        !round_buffer_requirements(buffer->size, rounded, buffer_capacity(device, buffer->usage)))
        return;
    out->size = rounded;
    out->alignment = osvgpu_page_bytes;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    out->memoryTypeBits = 1u << device->host_memory_type;
#else
    out->memoryTypeBits = 1u;
#endif
}

#include "vulkan/image_objects.inc"

static osvgpu_umd_resource_desc rgba8_4x_attachment_desc(VkExtent2D extent)
{
    osvgpu_mip_layout layout{};
    if (osvgpu_rgba8_4x_layout_make(extent.width, extent.height, &layout) ||
        layout.bytes > osvgpu_wddm_max_buffer_bytes)
        return {};
    osvgpu_umd_resource_desc desc{};
    desc.width = extent.width;
    desc.height = extent.height;
    desc.pitch = layout.levels[0].row_bytes;
    desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    desc.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
    desc.allocation_bytes = (layout.bytes + 4095u) & ~4095u;
    return desc;
}

static VkResult create_image_storage(VkDevice device, const VkImageCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkImage *out, bool private_resolve)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    VkDeviceSize size = 0, rounded = 0;
    VkImageCreateInfo normalized{};
    bool shared = false;
    if (info) {
        const auto chain_result = walk_create_info_chain(info->pNext, [&](const VkBaseInStructure &node) {
            if (node.sType != VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO) return VK_SUCCESS;
            const auto types = reinterpret_cast<const VkExternalMemoryImageCreateInfo &>(node).handleTypes;
            if (!types) return VK_SUCCESS;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
            if (device && device->external_memory_win32_enabled && !private_resolve &&
                types == win32_texture_type && win32_texture_shape(info->format, info->imageType,
                    info->tiling, info->usage, info->flags) && info->mipLevels == 1 &&
                info->arrayLayers == 1 && info->samples == VK_SAMPLE_COUNT_1_BIT &&
                info->extent.width <= graphics_max_extent(device->transfer->backend.spirv_extended).width &&
                info->extent.height <= graphics_max_extent(device->transfer->backend.spirv_extended).height &&
                info->initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
                shared = true;
                return VK_SUCCESS;
            }
#endif
            return VK_ERROR_FORMAT_NOT_SUPPORTED;
        });
        if (chain_result != VK_SUCCESS) return chain_result;
        normalized = normalized_image_create_info(*info);
        info = &normalized;
    }
    const auto graphics_extent = graphics_max_extent(graphics_enabled(device) &&
        device->transfer->backend.spirv_extended);
    const auto color_extent = graphics_color_extent(graphics_enabled(device) &&
        device->transfer->backend.spirv_extended,
        graphics_enabled(device) && device->transfer->backend.large_render_target);
    const VkImageUsageFlags color_usage = rgba8_usage |
        (shared ? VkImageUsageFlags{VK_IMAGE_USAGE_SAMPLED_BIT} : 0u) |
        (private_resolve && info && info->samples == VK_SAMPLE_COUNT_1_BIT ?
            VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0);
    bool rgba8_attachment = info && info->format == VK_FORMAT_R8G8B8A8_UNORM && !info->flags;
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    rgba8_attachment |= info && !private_resolve && maintenance2_device_enabled(device) &&
        (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        rgba8_extended_attachment(info->format, info->flags);
#endif
    // Only plain linear 1x RGBA8 targets reach the large extent.
    const auto target_extent = info && info->format == VK_FORMAT_R8G8B8A8_UNORM && !info->flags &&
        info->tiling == VK_IMAGE_TILING_LINEAR && info->samples == VK_SAMPLE_COUNT_1_BIT ?
        color_extent : graphics_extent;
    const bool layered_color = device && device->transfer && info &&
        device->transfer->backend.full_cube_backing && !private_resolve &&
        info->tiling == VK_IMAGE_TILING_LINEAR && info->samples == VK_SAMPLE_COUNT_1_BIT &&
        (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        info->arrayLayers && info->arrayLayers <= OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS;
    const bool rgba8_shape = graphics_enabled(device) && info && rgba8_attachment &&
        info->sType == VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO && info->imageType == VK_IMAGE_TYPE_2D &&
        info->usage && !(info->usage & ~color_usage) &&
        info->extent.width && info->extent.width <= target_extent.width &&
        info->extent.height && info->extent.height <= target_extent.height && info->extent.depth == 1 &&
        info->mipLevels == 1 && info->arrayLayers &&
        (info->arrayLayers == 1 || layered_color ||
            (!private_resolve && info->arrayLayers <= osvgpu_color_attachment_layers &&
                (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))) &&
        info->sharingMode == VK_SHARING_MODE_EXCLUSIVE && info->initialLayout == VK_IMAGE_LAYOUT_UNDEFINED;
    // The optimal 1x and 4x RGBA8 colour attachments of physical_rgba8_msaa4.
    const bool msaa_color_shape = rgba8_shape && device->transfer->backend.rgba8_msaa4 &&
        info->tiling == VK_IMAGE_TILING_OPTIMAL && !info->pNext &&
        (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        !(info->usage & ~osvgpu_msaa_color_usage);
    const bool rgba8_color = rgba8_shape &&
        (info->tiling == VK_IMAGE_TILING_LINEAR || msaa_color_shape) &&
        info->samples == VK_SAMPLE_COUNT_1_BIT &&
        // Without a color attachment use the image is a linear transfer image,
        // which needs maintenance1. Without that extension a source-only image
        // is made as an attachment, as before.
        (shared || private_resolve || (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
            !device->maintenance1_enabled);
#ifdef OSVGPU_GDI_PRESENT
    const bool gdi_color = info && info->sType == VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO &&
        graphics_enabled(device) && device->transfer->backend.spirv_attachment_work &&
        device->transfer->backend.spirv_extended && !info->flags &&
        info->format == VK_FORMAT_B8G8R8A8_UNORM && info->imageType == VK_IMAGE_TYPE_2D &&
        info->tiling == VK_IMAGE_TILING_OPTIMAL && info->usage && !(info->usage & ~gdi_swapchain_usage) &&
        info->extent.width && info->extent.width <= graphics_extent.width &&
        info->extent.height && info->extent.height <= graphics_extent.height && info->extent.depth == 1 &&
        info->mipLevels == 1 && info->arrayLayers == 1 && info->samples == VK_SAMPLE_COUNT_1_BIT &&
        info->sharingMode == VK_SHARING_MODE_EXCLUSIVE && info->initialLayout == VK_IMAGE_LAYOUT_UNDEFINED;
    const bool rgba8 = rgba8_color || gdi_color;
#else
    const bool rgba8 = rgba8_color;
#endif
    const bool rgba8_4x = (private_resolve || msaa_color_shape) && rgba8_shape && !info->pNext &&
        info->tiling == VK_IMAGE_TILING_OPTIMAL && info->samples == VK_SAMPLE_COUNT_4_BIT;
    // As in the format query, that 1x/4x attachment is not also an optimal target.
    const bool msaa_peer = msaa_color_shape && info->format == VK_FORMAT_R8G8B8A8_UNORM && !info->flags;
    const bool optimal_target = !msaa_peer && info && info->tiling == VK_IMAGE_TILING_OPTIMAL &&
        (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && graphics_enabled(device) &&
        device_optimal_color_target(device->transfer->backend, info->format);
    const auto allowed_optimal = optimal_target ?
        optimal_color_usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT :
        device && info ? optimal_image_usage(device, info->format) : 0;
    const auto optimal_extent = info ? (optimal_target ? graphics_extent.width :
        optimal_color_max_extent(info->format)) : 0;
    osvgpu_mip_layout optimal_layout{};
    const bool tiled_mips = device && device->transfer && info &&
        device->transfer->backend.optimal_mip_chains &&
        info->format == VK_FORMAT_R8G8B8A8_UNORM;
    const bool optimal_2d = info && info->imageType == VK_IMAGE_TYPE_2D && !info->flags &&
        info->arrayLayers == 1 && info->extent.depth == 1;
    const bool tiled_spatial = tiled_mips && device->transfer->backend.spirv_spatial_textures;
    const bool optimal_cube = tiled_spatial && info->imageType == VK_IMAGE_TYPE_2D &&
        info->flags == VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT && info->arrayLayers == 6 &&
        info->extent.width == info->extent.height && info->extent.depth == 1;
    const bool optimal_volume = tiled_spatial && info->imageType == VK_IMAGE_TYPE_3D &&
        !info->flags && info->arrayLayers == 1 && info->extent.depth <= 128;
    uint32_t tiled_array_bytes = 0;
    const bool optimal_color =
#ifdef OSVGPU_GDI_PRESENT
        // The legacy GDI image already selected pitch-linear RGBA storage.
        !gdi_color &&
#endif
        device && device->transfer &&
        device->transfer->backend.optimal_color_copy && device->transfer->backend.copy_pitch128 &&
        info && info->sType == VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO &&
        (optimal_target ? optimal_2d && info->mipLevels == 1 :
         optimal_2d || optimal_cube || optimal_volume) &&
        info->tiling == VK_IMAGE_TILING_OPTIMAL &&
        info->usage &&
        !(info->usage & ~(allowed_optimal | (optimal_target ? VkImageUsageFlags{0} : VkImageUsageFlags{VK_IMAGE_USAGE_STORAGE_BIT}))) &&
        // Storage images stay single-level 2D.
        (!(info->usage & VK_IMAGE_USAGE_STORAGE_BIT) || (optimal_2d && info->mipLevels == 1 &&
            ((device->transfer->backend.spirv_compute_storage_image && storage_image_format(info->format)) ||
             (device->transfer->backend.spirv_compute_image_atomics && storage_atomic_format(info->format))))) &&
        info->extent.width <= (optimal_volume ? 128u : optimal_cube ? 512u : optimal_extent) &&
        info->extent.height <= (optimal_volume ? 128u : optimal_cube ? 512u : optimal_extent) &&
        (info->mipLevels == 1 || (tiled_mips && info->mipLevels <=
            (optimal_cube ? optimal_cube_mip_levels :
             optimal_volume ? optimal_volume_mip_levels : optimal_2d_mip_levels))) &&
        info->samples == VK_SAMPLE_COUNT_1_BIT &&
        info->sharingMode == VK_SHARING_MODE_EXCLUSIVE && info->initialLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
        optimal_color_storage_format(info->format) &&
        (baseline_optimal_color(info->format) || device->transfer->backend.optimal_color_formats) &&
        (optimal_cube ? !osvgpu_rgba8_cube_mip_layout_make(
            info->extent.width, info->extent.height, info->mipLevels, &optimal_layout, &tiled_array_bytes) :
         optimal_volume ? !osvgpu_one_gob_volume_layout_make(4, info->extent.width,
            info->extent.height, info->extent.depth, info->mipLevels, &optimal_layout) :
         !osvgpu_color_mip_layout_make(optimal_color_storage_format(info->format),
            info->extent.width, info->extent.height, info->mipLevels, &optimal_layout));
    const bool packed_depth = info && info->format == VK_FORMAT_D24_UNORM_S8_UINT;
    const bool depth_attachment = graphics_enabled(device) && device->transfer->backend.spirv_depth_draw &&
        info && info->sType == VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO && !info->flags &&
        (info->format == VK_FORMAT_D16_UNORM ||
            (packed_depth && device->transfer->backend.d24s8)) && info->imageType == VK_IMAGE_TYPE_2D &&
        info->tiling == VK_IMAGE_TILING_OPTIMAL && info->usage &&
        (packed_depth ? !(info->usage & ~(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) :
            !(info->usage & ~(d16_usage | (device->transfer->backend.d16_readback ?
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0)))) &&
        info->extent.width && info->extent.width <= graphics_extent.width &&
        info->extent.height && info->extent.height <= graphics_extent.height && info->extent.depth == 1 &&
        info->mipLevels == 1 && info->arrayLayers &&
        info->arrayLayers <= (packed_depth ? 1u : osvgpu_color_attachment_layers) &&
        (info->samples == VK_SAMPLE_COUNT_1_BIT ||
            (info->samples == VK_SAMPLE_COUNT_4_BIT && info->arrayLayers == 1 && (packed_depth ?
                device->transfer->backend.rgba8_msaa4 : device->transfer->backend.d16_msaa4) &&
                info->usage == VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) &&
        info->sharingMode == VK_SHARING_MODE_EXCLUSIVE && info->initialLayout == VK_IMAGE_LAYOUT_UNDEFINED;
    // Transfer images keep requiring maintenance1 although the format query
    // reports them without it. Transfer copies of some narrow shapes stop the
    // guest on the released miniport, and no adapter capability reports a
    // fixed encoder yet. Lift this together with such a capability.
    // A sampled-only image records no copy.
    const bool sampled = !rgba8 && !rgba8_4x && !depth_attachment && info && sampled_enabled(device) &&
        (info->usage & VK_IMAGE_USAGE_SAMPLED_BIT) &&
        (info->imageType == VK_IMAGE_TYPE_2D || info->imageType == VK_IMAGE_TYPE_3D) &&
        ((info->imageType == VK_IMAGE_TYPE_2D && !info->flags && info->arrayLayers == 1) ||
            device->transfer->backend.spirv_spatial_textures) &&
        !(info->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) &&
        info->extent.width <= OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION &&
        info->extent.height <= OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION;
    const bool sampled_only = sampled && info->usage == VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!device || (!rgba8 && !rgba8_4x && !depth_attachment && !optimal_color &&
        ((!device->maintenance1_enabled && !sampled_only) ||
        !supported_linear_image_create_info(info, (device->host_image_copy_feature
            ? static_cast<VkImageUsageFlags>(VK_IMAGE_USAGE_HOST_TRANSFER_BIT) : 0u) |
            (sampled ? static_cast<VkImageUsageFlags>(VK_IMAGE_USAGE_SAMPLED_BIT) : 0u),
            device->transfer && device->transfer->backend.full_cube_backing ?
                full_cube_dimension : transfer_image_cube_limit,
            device->transfer && device->transfer->backend.full_cube_backing))) ||
        !valid_object_allocator(allocator))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    // A device with the sampled path makes no sampled image it cannot sample.
    if (!rgba8 && !rgba8_4x && !depth_attachment && info && sampled_enabled(device) &&
        (info->usage & VK_IMAGE_USAGE_SAMPLED_BIT) && !sampled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const uint32_t row_alignment = sampled ? OSVGPU_SPIRV_TEXTURE_PITCH_ALIGNMENT : 1u;
    const auto color_layout = rgba8 ? osvgpu_wddm_rgba8_attachment_layout(
        info->extent.width, info->extent.height, OSVGPU_LARGE_IMAGE_MAX_BYTES) :
        osvgpu_wddm_rgba8_layout{};
    const auto depth_layout = depth_attachment ? depth_attachment_layout(
        packed_depth ? OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT : OSVGPU_DXGI_FORMAT_D16_UNORM,
        info->extent, info->samples) :
        osvgpu_mip_level{};
    if (depth_attachment && !depth_layout.bytes) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const auto msaa = rgba8_4x ? rgba8_4x_attachment_desc(
        {info->extent.width, info->extent.height}) : osvgpu_umd_resource_desc{};
    if (rgba8_4x && !msaa.allocation_bytes) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (rgba8_4x) rounded = msaa.allocation_bytes;
    else if (rgba8) {
        if (!color_layout.bytes) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        rounded = VkDeviceSize{color_layout.bytes} * info->arrayLayers;
        // F02-31's cap on the layer counts it adds.
        if (info->arrayLayers > osvgpu_color_attachment_layers &&
                rounded > osvgpu_wddm_max_buffer_bytes)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        // Layers above the ordinary extent share the large single-layer bound,
        // the reported maxResourceSize.
        if (info->arrayLayers > 1 && (info->extent.width > graphics_extent.width ||
                info->extent.height > graphics_extent.height) &&
                rounded > OSVGPU_LARGE_IMAGE_MAX_BYTES)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    else if (depth_attachment) {
        if (!depth_layout.bytes) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        rounded = VkDeviceSize{depth_layout.bytes} * info->arrayLayers;
    }
    else if (optimal_color) rounded = optimal_cube ? tiled_array_bytes :
        (optimal_layout.bytes + osvgpu_page_bytes - 1) & ~(osvgpu_page_bytes - 1);
    else if ((info->imageType == VK_IMAGE_TYPE_3D || info->arrayLayers > 1) &&
        (!device->transfer || !device->transfer->backend.large_image_backing))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    else if (!image_storage_requirements(device, *info, size, rounded, row_alignment))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto *image = allocate_vulkan_object<VkImage_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!image) return VK_ERROR_OUT_OF_HOST_MEMORY;
    image->owner = device;
    image->type = info->imageType;
    image->format = info->format;
    image->create_initial_layout = info->initialLayout;
    image->extent = info->extent;
    image->array_layers = info->arrayLayers;
    image->flags = info->flags;
    image->mip_levels = info->mipLevels;
    image->tiling = info->tiling;
    image->samples = info->samples;
    image->usage = info->usage;
    image->layout = info->initialLayout;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    image->win32_shared = shared;
#endif
    for (uint32_t mip = 1; mip < image->mip_levels; ++mip)
        image->additional_mip_layouts[mip - 1] = info->initialLayout;
    // A linear transfer image is tightly packed; a sampled one pads its rows.
    image->row_pitch = rgba8_4x ? msaa.pitch : rgba8 ? color_layout.pitch : depth_attachment ? depth_layout.row_bytes :
        (static_cast<VkDeviceSize>(info->extent.width) *
         (optimal_color ? optimal_layout.texel_bytes : linear_texel_bytes(info->format)) +
            row_alignment - 1) / row_alignment * row_alignment;
    image->plane_pitch = image->row_pitch * image->extent.height;
    if (sampled && (image->type == VK_IMAGE_TYPE_3D || image->array_layers > 1))
        image->plane_pitch = osvgpu_spirv_texture_plane_bytes(image->plane_pitch);
    image->size = rounded;
    if (optimal_color) image->optimal_color_layout = optimal_layout;
    image->array_layers = info->arrayLayers;
    image->layer_stride = rounded / info->arrayLayers;
    image->live = true;
    if (allocator) image->allocator = *allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    const bool attachment = rgba8 || rgba8_4x || depth_attachment || (optimal_color && optimal_target);
    if (attachment && device->next_graphics_image_id == UINT64_MAX) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        free_vulkan_object(image, image->allocator);
        return VK_ERROR_TOO_MANY_OBJECTS;
    }
    if (attachment) image->graphics_id = ++device->next_graphics_image_id;
    image->serial = ++device->descriptor_generation;
    image->next = device->images;
    device->images = image;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = image;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_image(VkDevice device,
    const VkImageCreateInfo *info, const VkAllocationCallbacks *allocator, VkImage *out)
{
    // Public admission requires queue-ordered production and resolve.
    return create_image_storage(device, info, allocator, out, false);
}

#ifdef OSVGPU_RECORDING_TEST_FIXTURE
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_create_msaa_image(
    VkDevice device, const VkImageCreateInfo *info, VkImage *out)
{
    if (!info || info->samples != VK_SAMPLE_COUNT_4_BIT) {
        if (out) *out = VK_NULL_HANDLE;
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    return create_image_storage(device, info, nullptr, out, true);
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_create_resolve_destination(
    VkDevice device, const VkImageCreateInfo *info, VkImage *out)
{
    if (!info || info->pNext || info->samples != VK_SAMPLE_COUNT_1_BIT ||
        info->format != VK_FORMAT_R8G8B8A8_UNORM ||
        !(info->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        if (out) *out = VK_NULL_HANDLE;
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    return create_image_storage(device, info, nullptr, out, true);
}

#endif

static VKAPI_ATTR VkResult VKAPI_CALL create_image_view(VkDevice device,
    const VkImageViewCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkImageView *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO ||
        info->flags ||
        !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;

    const VkImageViewUsageCreateInfo *usage_info = nullptr;
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    if (walk_create_info_chain(info->pNext, [&](const VkBaseInStructure &node) {
            if (node.sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO && maintenance2_device_enabled(device)) {
                if (usage_info) return VK_ERROR_VALIDATION_FAILED;
                usage_info = reinterpret_cast<const VkImageViewUsageCreateInfo *>(&node);
            }
            return VK_SUCCESS;
        }) != VK_SUCCESS) return VK_ERROR_INITIALIZATION_FAILED;
#else
    if (!skip_create_info_chain(info->pNext)) return VK_ERROR_INITIALIZATION_FAILED;
#endif
    VkImage image = info->image;
    constexpr VkImageUsageFlags view_usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT
#ifdef OSVGPU_RECORDING_FIXTURE
        | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT
#endif
        ;
    if (!image || image->owner != device || !image->live || !image->memory ||
        !(image->usage & view_usage))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkImageUsageFlags usage = usage_info ? usage_info->usage : image->usage;
    if (!usage || (usage & ~image->usage)) return VK_ERROR_FEATURE_NOT_PRESENT;
    bool compatible_format = info->format == image->format;
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    if (rgba8_extended_attachment(image->format, image->flags)) {
        compatible_format |= info->format == VK_FORMAT_R8G8B8A8_UNORM;
        if (info->format == VK_FORMAT_B8G8R8A8_UNORM &&
            (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            return VK_ERROR_FEATURE_NOT_PRESENT;
    }
#endif
    // Only identity semantics are implemented; explicit channel selectors are
    // equivalent to IDENTITY for their respective output components.
    const VkComponentMapping &c = info->components;
    if ((c.r != VK_COMPONENT_SWIZZLE_IDENTITY && c.r != VK_COMPONENT_SWIZZLE_R) ||
        (c.g != VK_COMPONENT_SWIZZLE_IDENTITY && c.g != VK_COMPONENT_SWIZZLE_G) ||
        (c.b != VK_COMPONENT_SWIZZLE_IDENTITY && c.b != VK_COMPONENT_SWIZZLE_B) ||
        (c.a != VK_COMPONENT_SWIZZLE_IDENTITY && c.a != VK_COMPONENT_SWIZZLE_A))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const bool spatial = sampled_enabled(device) && device->transfer->backend.spirv_spatial_textures &&
        (image->usage & VK_IMAGE_USAGE_SAMPLED_BIT);
    const bool cube = spatial && image->array_layers == 6 && info->viewType == VK_IMAGE_VIEW_TYPE_CUBE;
    const bool volume = spatial && image->type == VK_IMAGE_TYPE_3D && info->viewType == VK_IMAGE_VIEW_TYPE_3D;
    const bool compatible_type = cube || volume ||
        (image->type == VK_IMAGE_TYPE_1D &&
            (info->viewType == VK_IMAGE_VIEW_TYPE_1D ||
                info->viewType == VK_IMAGE_VIEW_TYPE_1D_ARRAY)) ||
        (image->type == VK_IMAGE_TYPE_2D &&
            (info->viewType == VK_IMAGE_VIEW_TYPE_2D ||
                info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY));
    const VkImageSubresourceRange &range = info->subresourceRange;
    const bool packed = image->format == VK_FORMAT_D24_UNORM_S8_UINT;
    const VkImageAspectFlags aspects = packed ?
        VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT :
        image->format == VK_FORMAT_D16_UNORM ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    const uint32_t available = range.baseArrayLayer < image->array_layers
        ? image->array_layers - range.baseArrayLayer : 0;
    const uint32_t layer_count = range.layerCount == VK_REMAINING_ARRAY_LAYERS
        ? available : range.layerCount;
    const bool array_view = info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY ||
        info->viewType == VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    if (!compatible_type || !compatible_format ||
        !range.aspectMask || (range.aspectMask & ~aspects) ||
        range.baseMipLevel >= image->mip_levels || !range.levelCount ||
        (range.levelCount != VK_REMAINING_MIP_LEVELS &&
            range.levelCount > image->mip_levels - range.baseMipLevel) ||
        !layer_count || layer_count > available ||
        // A cube view is the image's six faces from layer 0.
        (cube ? range.baseArrayLayer != 0 || layer_count != 6 : (!array_view && layer_count != 1)))
        return VK_ERROR_FEATURE_NOT_PRESENT;

    auto *view = allocate_vulkan_object<VkImageView_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!view) return VK_ERROR_OUT_OF_HOST_MEMORY;
    view->owner = device;
    view->image = image;
    view->type = info->viewType;
    view->format = info->format;
    view->usage = usage;
    view->range = range;
    view->range.layerCount = layer_count;
    view->live = true;
    if (allocator) view->allocator = *allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    view->serial = ++device->descriptor_generation;
    view->next = image->views;
    image->views = view;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = view;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_image_view(VkDevice device,
    VkImageView view, const VkAllocationCallbacks *)
{
    if (!device || !view || view->owner != device || !view->live) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (view->image) {
        auto **link = &view->image->views;
        while (*link && *link != view) link = &(*link)->next;
        if (*link == view) *link = view->next;
    }
    for (auto *framebuffer = device->framebuffers; framebuffer; framebuffer = framebuffer->next)
        for (uint32_t i = 0; i < framebuffer->attachment_count; ++i)
            if (framebuffer->attachments[i] == view) framebuffer->attachments[i] = VK_NULL_HANDLE;
    view->live = false;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_IMAGE_VIEW,
        debug_utils_handle_key(view));
    const VkAllocationCallbacks allocator = view->allocator;
    free_vulkan_object(view, allocator);
}

static VKAPI_ATTR void VKAPI_CALL get_image_memory_requirements(VkDevice device,
    VkImage image, VkMemoryRequirements *out)
{
    if (!out) return;
    *out = {};
    if (!device || !image || image->owner != device || !image->live) return;
    out->size = image->size;
    out->alignment = osvgpu_page_bytes;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    out->memoryTypeBits = 1u << device->host_memory_type;
#else
    out->memoryTypeBits = 1u;
#endif
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (image->win32_shared) out->memoryTypeBits = 1u << win32_texture_memory_type;
#endif
}

static void clear_dedicated_requirements(VkMemoryRequirements2 *out)
{
    for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
         chain = chain->pNext) {
        if (chain->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS) {
            auto *dedicated = reinterpret_cast<VkMemoryDedicatedRequirements *>(chain);
            dedicated->prefersDedicatedAllocation = VK_FALSE;
            dedicated->requiresDedicatedAllocation = VK_FALSE;
        }
    }
}

#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
static VKAPI_ATTR void VKAPI_CALL get_device_buffer_memory_requirements(
    VkDevice device, const VkDeviceBufferMemoryRequirements *info,
    VkMemoryRequirements2 *out)
{
    if (!out) return;
    out->memoryRequirements = {};
    if (!device || !device->device_memory_requirements_fixture_enabled || !info || info->sType !=
        VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS || info->pNext ||
        !info->pCreateInfo || info->pCreateInfo->sType !=
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO || info->pCreateInfo->pNext ||
        info->pCreateInfo->flags ||
        info->pCreateInfo->sharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        info->pCreateInfo->queueFamilyIndexCount || info->pCreateInfo->pQueueFamilyIndices ||
        !info->pCreateInfo->usage || (info->pCreateInfo->usage &
        ~supported_buffer_usage)) return;
    VkDeviceSize rounded = 0;
    if (!round_buffer_requirements(info->pCreateInfo->size, rounded, buffer_capacity(device, info->pCreateInfo->usage))) return;
    out->memoryRequirements = {rounded, osvgpu_page_bytes, 1u};
    clear_dedicated_requirements(out);
}

static VKAPI_ATTR void VKAPI_CALL get_device_image_memory_requirements(
    VkDevice device, const VkDeviceImageMemoryRequirements *info,
    VkMemoryRequirements2 *out)
{
    if (!out) return;
    out->memoryRequirements = {};
    if (!device || !device->device_memory_requirements_fixture_enabled ||
        !device->maintenance1_enabled || !info || info->sType !=
        VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS || info->pNext ||
        !info->pCreateInfo || info->pCreateInfo->sType != VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO ||
        info->pCreateInfo->pNext || info->planeAspect) return;
    const VkImageCreateInfo &create = *info->pCreateInfo;
    if (create.flags || create.format != VK_FORMAT_R8_UNORM ||
        (create.imageType != VK_IMAGE_TYPE_1D && create.imageType != VK_IMAGE_TYPE_2D) ||
        create.tiling != VK_IMAGE_TILING_LINEAR || !create.usage ||
        (create.usage & ~supported_image_usage) || create.mipLevels != 1 ||
        create.arrayLayers != 1 || create.samples != VK_SAMPLE_COUNT_1_BIT ||
        create.sharingMode != VK_SHARING_MODE_EXCLUSIVE || create.queueFamilyIndexCount ||
        create.pQueueFamilyIndices || (create.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
        create.initialLayout != VK_IMAGE_LAYOUT_PREINITIALIZED)) return;
    VkDeviceSize size = 0, rounded = 0;
    if (!image_storage_requirements(device, create, size, rounded)) return;
    out->memoryRequirements = {rounded, osvgpu_page_bytes, 1u};
    clear_dedicated_requirements(out);
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL bind_buffer_memory(VkDevice, VkBuffer,
    VkDeviceMemory, VkDeviceSize);
static VkResult bind_buffer_storage(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize, uint64_t);
static VKAPI_ATTR VkResult VKAPI_CALL bind_image_memory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);

template <bool Core = false>
static VKAPI_ATTR void VKAPI_CALL get_buffer_memory_requirements2(VkDevice device,
    const VkBufferMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *out)
{
    if (!out) return;
    out->memoryRequirements = {};
    if (!device || (!Core && !device->memory_requirements2_enabled) || !info ||
        info->sType != VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2 ||
        !info->buffer) return;
    get_buffer_memory_requirements(device, info->buffer, &out->memoryRequirements);
    if (Core || device->dedicated_allocation_enabled) clear_dedicated_requirements(out);
}

template <bool Core = false>
static VKAPI_ATTR void VKAPI_CALL get_image_memory_requirements2(VkDevice device,
    const VkImageMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *out)
{
    if (!out) return;
    out->memoryRequirements = {};
    if (!device || (!Core && !device->memory_requirements2_enabled) || !info ||
        info->sType != VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2 ||
        !info->image || info->pNext) return;
    get_image_memory_requirements(device, info->image, &out->memoryRequirements);
    if (Core || device->dedicated_allocation_enabled) clear_dedicated_requirements(out);
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (info->image->win32_shared) {
        for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain; chain = chain->pNext)
            if (chain->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS) {
                auto *dedicated = reinterpret_cast<VkMemoryDedicatedRequirements *>(chain);
                dedicated->prefersDedicatedAllocation = dedicated->requiresDedicatedAllocation = VK_TRUE;
            }
    }
#endif
}

template <bool Core = false>
static VKAPI_ATTR void VKAPI_CALL get_image_sparse_memory_requirements2(
    VkDevice device, const VkImageSparseMemoryRequirementsInfo2 *info,
    uint32_t *count, VkSparseImageMemoryRequirements2 *)
{
    if (!count) return;
    *count = 0;
    if (!device || (!Core && !device->memory_requirements2_enabled) || !info ||
        info->sType != VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2 ||
        !info->image || info->image->owner != device || !info->image->live)
        return;
    // This profile rejects sparse image creation, so every valid image has no
    // sparse memory requirements and the output array must remain untouched.
}

static VKAPI_ATTR void VKAPI_CALL get_image_sparse_memory_requirements(
    VkDevice device, VkImage image, uint32_t *count,
    VkSparseImageMemoryRequirements *)
{
    if (!count) return;
    *count = 0;
    if (!device || !image || image->owner != device || !image->live)
        return;
    // Sparse image creation is not supported by this profile. Core Vulkan
    // requires zero requirements and no array writes for non-residency images.
}

static bool singleton_bind_indices(uint32_t count, const uint32_t *indices)
{
    return !count || (count == 1 && indices && indices[0] == 0);
}

template <bool Core = false>
static VKAPI_ATTR VkResult VKAPI_CALL bind_buffer_memory2(VkDevice device,
    uint32_t count, const VkBindBufferMemoryInfo *infos)
{
    if (!device || (!Core && !device->bind_memory2_enabled) || (count && !infos)) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &info = infos[i];
        if (info.sType != VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        if (Core || device->device_group_enabled) {
            const VkResult chain_result = walk_create_info_chain(info.pNext,
                [](const VkBaseInStructure &node) {
                    if (node.sType != VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_DEVICE_GROUP_INFO)
                        return VK_SUCCESS;
                    const auto &group = reinterpret_cast<const VkBindBufferMemoryDeviceGroupInfo &>(node);
                    return singleton_bind_indices(group.deviceIndexCount, group.pDeviceIndices)
                        ? VK_SUCCESS : VK_ERROR_VALIDATION_FAILED;
                });
            if (chain_result != VK_SUCCESS) return chain_result;
        }
        const VkResult result = bind_buffer_memory(device, info.buffer, info.memory, info.memoryOffset);
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}

template <bool Core = false>
static VKAPI_ATTR VkResult VKAPI_CALL bind_image_memory2(VkDevice device,
    uint32_t count, const VkBindImageMemoryInfo *infos)
{
    if (!device || (!Core && !device->bind_memory2_enabled) || (count && !infos)) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &info = infos[i];
        if (info.sType != VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO || (!Core && !device->device_group_enabled && info.pNext))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        if (Core || device->device_group_enabled) {
            const VkResult chain_result = walk_create_info_chain(info.pNext,
                [](const VkBaseInStructure &node) {
                    if (node.sType != VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_DEVICE_GROUP_INFO)
                        return VK_SUCCESS;
                    const auto &group = reinterpret_cast<const VkBindImageMemoryDeviceGroupInfo &>(node);
                    // This ICD creates singleton groups and no split-instance images.
                    if (group.splitInstanceBindRegionCount || group.deviceIndexCount > 1 ||
                        (group.deviceIndexCount &&
                         (!group.pDeviceIndices || group.pDeviceIndices[0] != 0)))
                        return VK_ERROR_VALIDATION_FAILED;
                    return VK_SUCCESS;
                });
            if (chain_result != VK_SUCCESS) return chain_result;
        }
        const VkResult result = bind_image_memory(device, info.image, info.memory, info.memoryOffset);
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_buffer(VkDevice, VkBuffer,
    const VkAllocationCallbacks *);

static VkResult bind_image_layer(VkDevice device, VkImage image,
    VkDeviceMemory memory, VkDeviceSize offset, VkBuffer *out)
{
    const VkAllocationCallbacks *allocator = image->allocator.pfnAllocation
        ? &image->allocator : nullptr;
    VkBuffer storage = allocate_vulkan_object<VkBuffer_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!storage) return VK_ERROR_OUT_OF_HOST_MEMORY;
    storage->owner = device;
    storage->slot = UINT32_MAX;
    storage->size = image->graphics_id ? image->layer_stride : image->size;
    storage->attachment_samples = image->samples;
    if (image->format == VK_FORMAT_D16_UNORM)
        storage->depth_attachment_format = OSVGPU_DXGI_FORMAT_D16_UNORM;
    else if (image->format == VK_FORMAT_D24_UNORM_S8_UINT)
        storage->depth_attachment_format = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    if (image->optimal_color_layout.count) {
        auto &desc = storage->optimal_color_desc;
        desc.width = image->extent.width;
        desc.height = image->extent.height;
        desc.pitch = image->optimal_color_layout.levels[0].row_bytes;
        desc.allocation_bytes = static_cast<UINT>(image->size);
        desc.format = image->graphics_id ? optimal_color_target_format(image->format) :
            optimal_color_storage_format(image->format);
        desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (image->optimal_color_layout.count << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
        if (image->type == VK_IMAGE_TYPE_3D) {
            desc.version = OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION;
            desc.shared_format = image->extent.depth;
        } else if (image->array_layers == 6) {
            desc.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
            desc.flags |= OSVGPU_UMD_RESOURCE_TILED_ARRAY |
                (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
        }
    }
    if (image->tiling == VK_IMAGE_TILING_LINEAR && !image->graphics_id &&
        image->type == VK_IMAGE_TYPE_2D && image->array_layers > 1 &&
        !(image->usage & VK_IMAGE_USAGE_SAMPLED_BIT) && image->flags == 0) {
        storage->linear_array_layers = image->array_layers;
        storage->linear_array_pitch = static_cast<uint32_t>(image->plane_pitch);
    }
    if (image->graphics_id)
        storage->attachment_extent = {image->extent.width, image->extent.height};
    storage->usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    storage->live = true;
    storage->allocator = image->allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    storage->next = device->owned_buffers;
    device->owned_buffers = storage;
    ReleaseSRWLockExclusive(&device->sync_lock);
    const VkResult result = bind_buffer_storage(device, storage, memory, offset, image->serial);
    if (result != VK_SUCCESS) {
        if (!storage->destroy_requested) {
            unlink_buffer(device, storage);
            free_vulkan_object(storage, storage->allocator);
        }
        return result;
    }
    *out = storage;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL bind_image_memory(VkDevice device,
    VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
    if (!device || !image || image->owner != device || !image->live || image->storage ||
        !memory || (offset & (osvgpu_page_bytes - 1)))
        return VK_ERROR_MEMORY_MAP_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    const bool range_invalid = offset > memory->size ||
        image->size > memory->size - offset;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (image->win32_shared != (memory->shared_texture != nullptr)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
#endif
    const bool wrong_dedicated_image = memory->dedicated_buffer_generation ||
        (memory->dedicated_image_serial &&
            (memory->dedicated_image_serial != image->serial || offset));
    if (device->memory_tearing_down || memory->owner != device || memory->freed ||
        wrong_dedicated_image || range_invalid) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return range_invalid ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_MEMORY_MAP_FAILED;
    }
    if (memory->image_refs >= osvgpu_max_memory_allocations) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_TOO_MANY_OBJECTS;
    }
    ++memory->image_refs;
    ReleaseSRWLockExclusive(&device->sync_lock);

    // A layered attachment binds one allocation per layer; every other image one.
    const uint32_t count = image->graphics_id ? image->array_layers : 1;
    const VkAllocationCallbacks *allocator = image->allocator.pfnAllocation ?
        &image->allocator : nullptr;
    VkBuffer *extra = allocate_vulkan_array<VkBuffer>(allocator, count - 1);
    VkBuffer storage = nullptr;
    uint32_t bound = 0;
    VkResult result = count > 1 && !extra ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
    for (; result == VK_SUCCESS && bound < count; ++bound) {
        result = bind_image_layer(device, image, memory,
            offset + bound * image->layer_stride, bound ? &extra[bound - 1] : &storage);
        if (result != VK_SUCCESS) break;
    }
    AcquireSRWLockExclusive(&device->sync_lock);
    const bool memory_was_freed = memory->owner != device || memory->freed ||
        device->memory_tearing_down;
    if (result == VK_SUCCESS && !memory_was_freed) {
        image->storage = storage;
        image->additional_attachment_layers = extra;
        image->memory = memory;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        if (image->win32_shared) image->layout = VK_IMAGE_LAYOUT_GENERAL;
#endif
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    if (result != VK_SUCCESS || memory_was_freed) {
        for (uint32_t layer = 0; layer < bound; ++layer)
            destroy_buffer(device, layer ? extra[layer - 1] : storage, nullptr);
        free_vulkan_array(extra, image->allocator);
        release_memory_reference(device, memory, true);
        return result != VK_SUCCESS ? result : VK_ERROR_MEMORY_MAP_FAILED;
    }
    return VK_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
static bool fixture_host_copy_region_valid(VkImage image,
    const VkMemoryToImageCopy *region, VkDeviceSize &row_length,
    VkDeviceSize &image_height, VkDeviceSize &row_bytes,
    VkDeviceSize &rows, VkDeviceSize &source_end)
{
    if (!image || !region || region->sType != VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY ||
        region->pNext || !region->pHostPointer || region->imageSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
        region->imageSubresource.mipLevel || region->imageSubresource.baseArrayLayer ||
        region->imageSubresource.layerCount != 1 || region->imageOffset.x ||
        region->imageOffset.y || region->imageOffset.z || image->type != VK_IMAGE_TYPE_2D ||
        image->format != VK_FORMAT_R8_UNORM || image->tiling != VK_IMAGE_TILING_LINEAR ||
        region->imageExtent.width != image->extent.width ||
        region->imageExtent.height != image->extent.height || region->imageExtent.depth != 1 ||
        !region->imageExtent.width || !region->imageExtent.height)
        return false;
    row_length = region->memoryRowLength ? region->memoryRowLength : region->imageExtent.width;
    image_height = region->memoryImageHeight ? region->memoryImageHeight : region->imageExtent.height;
    if (row_length < region->imageExtent.width || row_length > INT32_MAX ||
        image_height < region->imageExtent.height ||
        row_length > UINT64_MAX / image_height)
        return false;
    row_bytes = region->imageExtent.width;
    rows = region->imageExtent.height;
    const VkDeviceSize row_offset = (rows - 1) * row_length;
    if (row_offset > UINT64_MAX - row_bytes)
        return false;
    source_end = row_offset + row_bytes;
    return row_bytes <= image->row_pitch && rows <= image->extent.height &&
        image->row_pitch <= UINT64_MAX / rows &&
        image->row_pitch * rows <= image->size &&
        reinterpret_cast<uintptr_t>(region->pHostPointer) <= UINTPTR_MAX - source_end;
}

static bool fixture_host_copy_ranges_overlap(const void *a, VkDeviceSize a_pitch,
    VkDeviceSize a_width, VkDeviceSize a_rows, const void *b,
    VkDeviceSize b_pitch, VkDeviceSize b_width, VkDeviceSize b_rows)
{
    const uintptr_t ap = reinterpret_cast<uintptr_t>(a);
    const uintptr_t bp = reinterpret_cast<uintptr_t>(b);
    for (VkDeviceSize ay = 0; ay < a_rows; ++ay) {
        const uintptr_t ab = ap + ay * a_pitch;
        const uintptr_t ae = ab + a_width;
        for (VkDeviceSize by = 0; by < b_rows; ++by) {
            const uintptr_t bb = bp + by * b_pitch;
            const uintptr_t be = bb + b_width;
            if (ab < be && bb < ae) return true;
        }
    }
    return false;
}

static VKAPI_ATTR VkResult VKAPI_CALL copy_memory_to_image(VkDevice device,
    VkImage image, VkImageLayout layout, VkHostImageCopyFlags flags, uint32_t count,
    const VkMemoryToImageCopy *regions)
{
    if (!device || !count || !regions ||
        (flags & ~VK_HOST_IMAGE_COPY_MEMCPY_BIT)) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->lost || device->queue_busy || device->timeline_head ||
        device->timeline_progressing) {
        const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST : VK_ERROR_INITIALIZATION_FAILED;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return result;
    }
    if (!image || image->owner != device || !image->live || image->destroy_requested ||
        image->destroying || !image->storage || !image->storage->allocation || !image->memory ||
        image->memory->freed || !(image->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) ||
        (layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && !(image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) || image->pending_uses ||
        image->layout != layout || (layout != VK_IMAGE_LAYOUT_GENERAL &&
            layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    for (uint32_t i = 0; i < count; ++i) {
        VkDeviceSize pitch, height, bytes, rows, end;
        if (!fixture_host_copy_region_valid(image, &regions[i], pitch, height, bytes, rows, end) ||
            reinterpret_cast<uintptr_t>(regions[i].pHostPointer) > UINTPTR_MAX - end ||
            ((flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT) &&
                (regions[i].memoryRowLength || regions[i].memoryImageHeight))) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    // This supported profile copies the entire same subresource for every
    // region, so two regions necessarily write the same image bytes.
    if (count > 1) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT) {
        VkSubresourceLayout layout{};
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        linear_image_subresource_layout(image->row_pitch, image->extent.height,
            &subresource, &layout);
        if (image->row_pitch != image->extent.width ||
            layout.size != static_cast<VkDeviceSize>(image->row_pitch) * image->extent.height) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    auto *dst = static_cast<unsigned char *>(image->memory->backing) + image->storage->memory_offset;
    if (fixture_host_copy_ranges_overlap(regions[0].pHostPointer,
            regions[0].memoryRowLength ? regions[0].memoryRowLength : regions[0].imageExtent.width,
            regions[0].imageExtent.width, regions[0].imageExtent.height, dst,
            image->row_pitch, image->extent.width, image->extent.height)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    for (uint32_t i = 0; i < count; ++i) {
        VkDeviceSize pitch, height, bytes, rows, end;
        fixture_host_copy_region_valid(image, &regions[i], pitch, height, bytes, rows, end);
        const auto *src = static_cast<const unsigned char *>(regions[i].pHostPointer);
        for (VkDeviceSize y = 0; y < rows; ++y)
            std::memmove(dst + y * image->row_pitch, src + y * pitch, static_cast<size_t>(bytes));
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL copy_image_to_memory(VkDevice device,
    VkImage image, VkImageLayout layout, VkHostImageCopyFlags flags, uint32_t count,
    const VkImageToMemoryCopy *regions)
{
    if (!device || !count || !regions ||
        (flags & ~VK_HOST_IMAGE_COPY_MEMCPY_BIT)) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->lost || device->queue_busy || device->timeline_head || device->timeline_progressing) {
        const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST : VK_ERROR_INITIALIZATION_FAILED;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return result;
    }
    if (!image || image->owner != device || !image->live || image->destroy_requested ||
        image->destroying || !image->storage || !image->storage->allocation || !image->memory ||
        image->memory->freed || !(image->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) ||
        (layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) || image->pending_uses ||
        image->layout != layout || (layout != VK_IMAGE_LAYOUT_GENERAL &&
            layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    for (uint32_t i = 0; i < count; ++i) {
        VkMemoryToImageCopy region{};
        region.sType = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY;
        region.pNext = regions[i].pNext;
        region.pHostPointer = regions[i].pHostPointer;
        region.memoryRowLength = regions[i].memoryRowLength;
        region.memoryImageHeight = regions[i].memoryImageHeight;
        region.imageSubresource = regions[i].imageSubresource;
        region.imageOffset = regions[i].imageOffset;
        region.imageExtent = regions[i].imageExtent;
        VkDeviceSize pitch, height, bytes, rows, end;
        if (!fixture_host_copy_region_valid(image, &region, pitch, height, bytes, rows, end) ||
            regions[i].sType != VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY || regions[i].pNext ||
            !regions[i].pHostPointer || reinterpret_cast<uintptr_t>(regions[i].pHostPointer) > UINTPTR_MAX - end ||
            ((flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT) &&
                (regions[i].memoryRowLength || regions[i].memoryImageHeight))) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    const auto *src = static_cast<const unsigned char *>(image->memory->backing) + image->storage->memory_offset;
    if (flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT) {
        VkSubresourceLayout layout{};
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        linear_image_subresource_layout(image->row_pitch, image->extent.height,
            &subresource, &layout);
        if (image->row_pitch != image->extent.width ||
            layout.size != static_cast<VkDeviceSize>(image->row_pitch) * image->extent.height) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &a = regions[i];
        const VkDeviceSize ap = a.memoryRowLength ? a.memoryRowLength : a.imageExtent.width;
        if (fixture_host_copy_ranges_overlap(a.pHostPointer, ap, a.imageExtent.width,
                a.imageExtent.height, src, image->row_pitch, image->extent.width,
                image->extent.height)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        for (uint32_t j = 0; j < i; ++j) {
            const auto &b = regions[j];
            const VkDeviceSize bp = b.memoryRowLength ? b.memoryRowLength : b.imageExtent.width;
            if (fixture_host_copy_ranges_overlap(a.pHostPointer, ap, a.imageExtent.width,
                    a.imageExtent.height, b.pHostPointer, bp, b.imageExtent.width,
                    b.imageExtent.height)) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &region = regions[i];
        const VkDeviceSize pitch = region.memoryRowLength ? region.memoryRowLength : region.imageExtent.width;
        const VkDeviceSize rows = region.imageExtent.height;
        auto *dst = static_cast<unsigned char *>(region.pHostPointer);
        for (VkDeviceSize y = 0; y < rows; ++y)
            std::memmove(dst + y * pitch, src + y * image->row_pitch, region.imageExtent.width);
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL copy_image_to_image(VkDevice device,
    const VkCopyImageToImageInfo *info)
{
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO ||
        info->pNext || info->flags || !info->regionCount || !info->pRegions)
        return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkImage src = info->srcImage, dst = info->dstImage;
    const auto supported_image = [&](VkImage image, VkImageUsageFlags usage,
        VkImageLayout layout) {
        return image && image->owner == device && image->live && !image->destroy_requested &&
            !image->destroying && image->storage && image->storage->allocation && image->memory &&
            !image->memory->freed && (image->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) &&
            (layout == VK_IMAGE_LAYOUT_GENERAL || (image->usage & usage)) && !image->pending_uses && image->layout == layout &&
            (layout == VK_IMAGE_LAYOUT_GENERAL ||
                (layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && usage == VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
                (layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && usage == VK_IMAGE_USAGE_TRANSFER_DST_BIT)) &&
            image->type == VK_IMAGE_TYPE_2D && image->format == VK_FORMAT_R8_UNORM &&
            image->tiling == VK_IMAGE_TILING_LINEAR && image->extent.depth == 1;
    };
    if (device->lost || device->queue_busy || device->timeline_head || device->timeline_progressing ||
        !supported_image(src, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, info->srcImageLayout) ||
        !supported_image(dst, VK_IMAGE_USAGE_TRANSFER_DST_BIT, info->dstImageLayout) ||
        src->format != dst->format || src->extent.width != dst->extent.width ||
        src->extent.height != dst->extent.height || src->extent.depth != dst->extent.depth ||
        src->tiling != dst->tiling || src->usage != dst->usage ||
        src->create_initial_layout != dst->create_initial_layout) {
        const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST : VK_ERROR_INITIALIZATION_FAILED;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return result;
    }
    // Validate all regions and reject any read/write intersection when images
    // share a backing allocation. This makes the entire batch safe to execute
    // in order without exposing partial results for invalid input.
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &r = info->pRegions[i];
        if (r.sType != VK_STRUCTURE_TYPE_IMAGE_COPY_2 || r.pNext ||
            r.srcSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
            r.dstSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
            r.srcSubresource.mipLevel || r.dstSubresource.mipLevel ||
            r.srcSubresource.baseArrayLayer || r.dstSubresource.baseArrayLayer ||
            r.srcSubresource.layerCount != 1 || r.dstSubresource.layerCount != 1 ||
            r.srcOffset.x < 0 || r.srcOffset.y < 0 || r.srcOffset.z ||
            r.dstOffset.x < 0 || r.dstOffset.y < 0 || r.dstOffset.z ||
            !r.extent.width || !r.extent.height || r.extent.depth != 1 ||
            static_cast<uint64_t>(r.srcOffset.x) + r.extent.width > src->extent.width ||
            static_cast<uint64_t>(r.srcOffset.y) + r.extent.height > src->extent.height ||
            static_cast<uint64_t>(r.dstOffset.x) + r.extent.width > dst->extent.width ||
            static_cast<uint64_t>(r.dstOffset.y) + r.extent.height > dst->extent.height) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    // Every destination region addresses the same linear subresource.
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &a = info->pRegions[i];
        for (uint32_t j = 0; j < i; ++j) {
            const auto &b = info->pRegions[j];
            if (static_cast<uint64_t>(a.dstOffset.x) < static_cast<uint64_t>(b.dstOffset.x) + b.extent.width &&
                static_cast<uint64_t>(b.dstOffset.x) < static_cast<uint64_t>(a.dstOffset.x) + a.extent.width &&
                static_cast<uint64_t>(a.dstOffset.y) < static_cast<uint64_t>(b.dstOffset.y) + b.extent.height &&
                static_cast<uint64_t>(b.dstOffset.y) < static_cast<uint64_t>(a.dstOffset.y) + a.extent.height) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
    }
    if (src->memory->backing == dst->memory->backing) {
        for (uint32_t si = 0; si < info->regionCount; ++si) {
            const auto &srgn = info->pRegions[si];
            for (uint32_t di = 0; di < info->regionCount; ++di) {
                const auto &drgn = info->pRegions[di];
                const VkDeviceSize src_base = src->storage->memory_offset +
                    static_cast<VkDeviceSize>(srgn.srcOffset.y) * src->row_pitch + srgn.srcOffset.x;
                const VkDeviceSize dst_base = dst->storage->memory_offset +
                    static_cast<VkDeviceSize>(drgn.dstOffset.y) * dst->row_pitch + drgn.dstOffset.x;
                for (uint32_t sy = 0; sy < srgn.extent.height; ++sy) {
                    const VkDeviceSize sr = src_base + static_cast<VkDeviceSize>(sy) * src->row_pitch;
                    for (uint32_t dy = 0; dy < drgn.extent.height; ++dy) {
                        const VkDeviceSize dr = dst_base + static_cast<VkDeviceSize>(dy) * dst->row_pitch;
                        if (sr < dr + drgn.extent.width && dr < sr + srgn.extent.width) {
                            ReleaseSRWLockExclusive(&device->sync_lock);
                            return VK_ERROR_INITIALIZATION_FAILED;
                        }
                    }
                }
            }
        }
    }
    auto *src_bytes = static_cast<const unsigned char *>(src->memory->backing) + src->storage->memory_offset;
    auto *dst_bytes = static_cast<unsigned char *>(dst->memory->backing) + dst->storage->memory_offset;
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &r = info->pRegions[i];
        for (uint32_t y = 0; y < r.extent.height; ++y) {
            const auto *s = src_bytes + static_cast<VkDeviceSize>(r.srcOffset.y + static_cast<int32_t>(y)) * src->row_pitch + r.srcOffset.x;
            auto *d = dst_bytes + static_cast<VkDeviceSize>(r.dstOffset.y + static_cast<int32_t>(y)) * dst->row_pitch + r.dstOffset.x;
            std::memcpy(d, s, r.extent.width);
        }
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image(
    VkDevice device, VkImage image, VkImageLayout layout, uint32_t count,
    const VkMemoryToImageCopy *regions)
{ return copy_memory_to_image(device, image, layout, 0, count, regions); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image_ext(
    VkDevice device, VkImage image, VkImageLayout layout, uint32_t count,
    const VkMemoryToImageCopyEXT *regions)
{ return copy_memory_to_image(device, image, layout, 0, count,
    reinterpret_cast<const VkMemoryToImageCopy *>(regions)); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory(
    VkDevice device, VkImage image, VkImageLayout layout, uint32_t count,
    const VkImageToMemoryCopy *regions)
{ return copy_image_to_memory(device, image, layout, 0, count, regions); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory_ext(
    VkDevice device, VkImage image, VkImageLayout layout, uint32_t count,
    const VkImageToMemoryCopyEXT *regions)
{ return copy_image_to_memory(device, image, layout, 0, count,
    reinterpret_cast<const VkImageToMemoryCopy *>(regions)); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image_info(
    VkDevice device, const VkCopyMemoryToImageInfo *info)
{
    if (!info || info->sType != VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO ||
        info->pNext || (info->flags & ~VK_HOST_IMAGE_COPY_MEMCPY_BIT))
        return VK_ERROR_INITIALIZATION_FAILED;
    return copy_memory_to_image(device, info->dstImage, info->dstImageLayout,
        info->flags, info->regionCount, info->pRegions);
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_memory_to_image_info_ext(
    VkDevice device, const VkCopyMemoryToImageInfoEXT *info)
{ return osvgpu_vulkan_fixture_copy_memory_to_image_info(device,
    reinterpret_cast<const VkCopyMemoryToImageInfo *>(info)); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory_info(
    VkDevice device, const VkCopyImageToMemoryInfo *info)
{
    if (!info || info->sType != VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO ||
        info->pNext || (info->flags & ~VK_HOST_IMAGE_COPY_MEMCPY_BIT))
        return VK_ERROR_INITIALIZATION_FAILED;
    return copy_image_to_memory(device, info->srcImage, info->srcImageLayout,
        info->flags, info->regionCount, info->pRegions);
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_memory_info_ext(
    VkDevice device, const VkCopyImageToMemoryInfoEXT *info)
{ return osvgpu_vulkan_fixture_copy_image_to_memory_info(device,
    reinterpret_cast<const VkCopyImageToMemoryInfo *>(info)); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_image(
    VkDevice device, const VkCopyImageToImageInfo *info)
{ return copy_image_to_image(device, info); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_copy_image_to_image_ext(
    VkDevice device, const VkCopyImageToImageInfoEXT *info)
{ return copy_image_to_image(device, reinterpret_cast<const VkCopyImageToImageInfo *>(info)); }
extern "C" void VKAPI_CALL osvgpu_vulkan_fixture_set_queue_busy_for_test(
    VkDevice device, VkBool32 busy)
{
    if (!device) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    device->queue_busy = busy != VK_FALSE;
    ReleaseSRWLockExclusive(&device->sync_lock);
}

// The fixture models the host-image-copy layout subset accepted by this
// private image profile. Production remains gated on hostImageCopy capability.
static bool fixture_host_copy_source_layout(VkImageLayout layout)
{
    return layout == VK_IMAGE_LAYOUT_GENERAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
}

static bool fixture_host_copy_destination_layout(VkImageLayout layout)
{
    return layout == VK_IMAGE_LAYOUT_GENERAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
}

static VKAPI_ATTR VkResult VKAPI_CALL transition_image_layout(VkDevice device,
    uint32_t count, const VkHostImageLayoutTransitionInfo *transitions)
{
    if (!device || !count || !transitions) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->lost || device->queue_busy || device->timeline_head ||
        device->timeline_progressing) {
        const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST :
            VK_ERROR_INITIALIZATION_FAILED;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return result;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &transition = transitions[i];
        VkImage image = transition.image;
        const auto &range = transition.subresourceRange;
        const bool old_valid = transition.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED ||
            transition.oldLayout == VK_IMAGE_LAYOUT_PREINITIALIZED ||
            fixture_host_copy_source_layout(transition.oldLayout);
        const auto layout_usage_valid = [&](VkImageLayout layout) {
            if (!image) return false;
            if (layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
                return (image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
            if (layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
                return (image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
            return true;
        };
        if (transition.sType != VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO ||
            transition.pNext || !image || image->owner != device || !image->live ||
            image->destroy_requested || image->destroying || !image->storage ||
            !image->storage->allocation || !image->memory || image->memory->freed ||
            !(image->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) || image->pending_uses ||
            range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || range.baseMipLevel != 0 ||
            (range.levelCount != 1 && range.levelCount != VK_REMAINING_MIP_LEVELS) ||
            range.baseArrayLayer != 0 ||
            (range.layerCount != 1 && range.layerCount != VK_REMAINING_ARRAY_LAYERS) ||
            !old_valid || !fixture_host_copy_destination_layout(transition.newLayout) ||
            !layout_usage_valid(transition.oldLayout) ||
            !layout_usage_valid(transition.newLayout) ||
            (transition.oldLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
                image->layout != transition.oldLayout)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        // Reject duplicate subresource entries rather than allowing the batch
        // to rely on order-dependent intermediate layouts.
        for (uint32_t j = 0; j < i; ++j) {
            if (transitions[j].image == image) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
    }
    // Validation is complete for the entire batch; commit atomically.
    for (uint32_t i = 0; i < count; ++i)
        transitions[i].image->layout = transitions[i].newLayout;
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL
osvgpu_vulkan_fixture_transition_image_layout(VkDevice device, uint32_t count,
    const VkHostImageLayoutTransitionInfo *transitions)
{ return transition_image_layout(device, count, transitions); }
#endif

static VKAPI_ATTR void VKAPI_CALL get_image_subresource_layout(VkDevice device,
    VkImage image, const VkImageSubresource *subresource, VkSubresourceLayout *out)
{
    if (!out) return;
    *out = {};
    if (!device || !image || image->owner != device || !image->live ||
        image->tiling != VK_IMAGE_TILING_LINEAR || !subresource ||
        subresource->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
        subresource->mipLevel || subresource->arrayLayer >= image->array_layers)
        return;
    out->rowPitch = image->row_pitch;
    out->depthPitch = image->plane_pitch;
    out->size = out->depthPitch * image->extent.depth;
    out->arrayPitch = image->graphics_id && image->array_layers > 1 ? image->layer_stride : out->size;
    out->offset = out->arrayPitch * subresource->arrayLayer;
}

// Shared implementation for the Vulkan 1.4 / maintenance5 / host-image-copy
// spellings. Production dispatch remains withheld until those versions or
// extensions are part of the supported device profile.
[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL get_image_subresource_layout2(VkDevice device,
    VkImage image, const VkImageSubresource2 *subresource, VkSubresourceLayout2 *out)
{
    if (!out) return;
    out->subresourceLayout = {};
    if (out->sType != VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2 || !device || !image ||
        image->owner != device || !image->live || image->tiling != VK_IMAGE_TILING_LINEAR || !subresource ||
        subresource->sType != VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2 || subresource->pNext ||
        subresource->imageSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
        subresource->imageSubresource.mipLevel ||
        subresource->imageSubresource.arrayLayer >= image->array_layers)
        return;
    get_image_subresource_layout(device, image, &subresource->imageSubresource,
        &out->subresourceLayout);
    for (auto *next = static_cast<VkBaseOutStructure *>(out->pNext); next; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE)
            reinterpret_cast<VkSubresourceHostMemcpySize *>(next)->size = out->subresourceLayout.size;
    }
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_get_image_subresource_layout2(VkDevice device, VkImage image,
    const VkImageSubresource2 *subresource, VkSubresourceLayout2 *out)
{ get_image_subresource_layout2(device, image, subresource, out); }

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL get_device_image_subresource_layout(
    VkDevice device, const VkDeviceImageSubresourceInfo *info, VkSubresourceLayout2 *out)
{
    if (!out) return;
    out->subresourceLayout = {};
    if (out->sType != VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2 || !device || !info ||
        info->sType != VK_STRUCTURE_TYPE_DEVICE_IMAGE_SUBRESOURCE_INFO || info->pNext ||
        !supported_linear_image_create_info(info->pCreateInfo) || !info->pSubresource ||
        info->pSubresource->sType != VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2 ||
        info->pSubresource->pNext)
        return;
    VkDeviceSize size = 0, rounded = 0;
    if (!image_storage_requirements(device, *info->pCreateInfo, size, rounded)) return;
    const auto &create = *info->pCreateInfo;
    const auto &sub = info->pSubresource->imageSubresource;
    if (sub.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || sub.mipLevel ||
        sub.arrayLayer >= create.arrayLayers) return;
    auto &layout = out->subresourceLayout;
    layout.rowPitch = VkDeviceSize{create.extent.width} * linear_texel_bytes(create.format);
    layout.depthPitch = layout.rowPitch * create.extent.height;
    layout.size = layout.depthPitch * create.extent.depth;
    layout.arrayPitch = layout.size;
    layout.offset = layout.arrayPitch * sub.arrayLayer;
    for (auto *next = static_cast<VkBaseOutStructure *>(out->pNext); next; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE)
            reinterpret_cast<VkSubresourceHostMemcpySize *>(next)->size = out->subresourceLayout.size;
    }
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_get_device_image_subresource_layout(
    VkDevice device, const VkDeviceImageSubresourceInfo *info, VkSubresourceLayout2 *out)
{ get_device_image_subresource_layout(device, info, out); }
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_get_device_image_subresource_layout_khr(
    VkDevice device, const VkDeviceImageSubresourceInfoKHR *info, VkSubresourceLayout2KHR *out)
{ get_device_image_subresource_layout(device, info, out); }
#endif
#endif

#include "vulkan/memory_priority.inc"
#include "vulkan/win32_memory.inc"

/* Skip structures the driver does not recognise, as the specification asks.
 * Requests for capabilities this device lacks (allocation flags, external
 * handle export or import) are still refused. */
static bool memory_allocate_chain_supported(VkDevice device, const VkMemoryAllocateInfo &info,
    float &priority, uint64_t &buffer_generation, uint64_t &image_serial
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    , osvgpu_shared_memory_request &shared
#endif
    )
{
    return walk_create_info_chain(info.pNext, [&](const VkBaseInStructure &node) {
        if (node.sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO) {
            const auto &allocation = reinterpret_cast<const VkMemoryAllocateFlagsInfo &>(node);
            if (allocation.flags &&
                ((osvgpu_device_api_version < VK_API_VERSION_1_1 && !device->device_group_enabled) ||
                 allocation.flags != VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT || allocation.deviceMask != 1))
                return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (node.sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) {
            const auto types = reinterpret_cast<const VkExportMemoryAllocateInfo &>(node).handleTypes;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
            if (device->external_memory_win32_enabled) shared.export_types = types;
            else
#endif
            if (types) return VK_ERROR_FEATURE_NOT_PRESENT;
        }
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        if (node.sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR)
            shared.import = &reinterpret_cast<const VkImportMemoryWin32HandleInfoKHR &>(node);
        else if (node.sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_WIN32_HANDLE_INFO_KHR)
            shared.win32 = &reinterpret_cast<const VkExportMemoryWin32HandleInfoKHR &>(node);
#endif
        if ((osvgpu_device_api_version >= VK_API_VERSION_1_1
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
                || device->external_memory_win32_enabled
#endif
             ) &&
            node.sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO) {
            const auto &allocation = reinterpret_cast<const VkMemoryDedicatedAllocateInfo &>(node);
            if (allocation.image && allocation.buffer)
                return VK_ERROR_VALIDATION_FAILED;
            if (auto buffer = allocation.buffer) {
                VkDeviceSize requirements = 0;
                if (buffer->owner != device || !buffer->live || buffer->destroy_requested ||
                    !round_buffer_requirements(buffer->size, requirements, buffer_capacity(device, buffer->usage)) ||
                    requirements > info.allocationSize)
                    return VK_ERROR_VALIDATION_FAILED;
                buffer_generation = buffer->generation;
            }
            if (auto image = allocation.image) {
                if (image->owner != device || !image->live || image->destroy_requested ||
                    image->size > info.allocationSize)
                    return VK_ERROR_VALIDATION_FAILED;
                image_serial = image->serial;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
                shared.image = image;
#endif
            }
        }
        return read_memory_priority(device, node, priority) ?
            VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT;
    }) == VK_SUCCESS;
}

static bool buffer_create_chain_supported(const void *next)
{
    for (auto *chain = static_cast<const VkBaseInStructure *>(next); chain;
         chain = chain->pNext)
        if (chain->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO &&
            reinterpret_cast<const VkExternalMemoryBufferCreateInfo *>(chain)->handleTypes)
            return false;
    return true;
}

static void rollback_memory_reservation(VkDevice device, VkDeviceSize committed)
{
    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->memory_allocation_count) --device->memory_allocation_count;
    const VkDeviceSize held = device->allocated_memory_bytes;
    if (committed <= device->allocated_memory_bytes)
        device->allocated_memory_bytes -= committed;
    else
        device->allocated_memory_bytes = 0;
    osvgpu_process_memory_bytes -= held - device->allocated_memory_bytes;
    if (device->memory_operations_in_flight)
        --device->memory_operations_in_flight;
    WakeAllConditionVariable(&device->sync_changed);
    ReleaseSRWLockExclusive(&device->sync_lock);
}

static VKAPI_ATTR VkResult VKAPI_CALL allocate_memory(VkDevice device,
    const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator,
    VkDeviceMemory *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    float priority = osvgpu_default_memory_priority;
    uint64_t buffer_generation = 0, image_serial = 0;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    osvgpu_shared_memory_request shared{};
#endif
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO ||
        !info->allocationSize || !valid_object_allocator(allocator) ||
        !memory_allocate_chain_supported(device, *info, priority, buffer_generation, image_serial
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
            , shared
#endif
            ))
        return VK_ERROR_FEATURE_NOT_PRESENT;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    const bool is_shared = shared.import || shared.export_types;
    if (info->memoryTypeIndex != (is_shared ? win32_texture_memory_type : device->host_memory_type) ||
        (shared.image && shared.image->win32_shared != is_shared) ||
        (shared.win32 && !shared.export_types) ||
        (is_shared && (!shared.image || info->allocationSize != shared.image->size)))
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
#else
    if (info->memoryTypeIndex != 0) return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
    const VkDeviceSize committed = (info->allocationSize + osvgpu_page_bytes - 1) &
        ~(osvgpu_page_bytes - 1);
    if (committed < info->allocationSize || committed > osvgpu_memory_heap_bytes)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    AcquireSRWLockExclusive(&device->sync_lock);
    const bool tearing_down = device->memory_tearing_down;
    if (tearing_down ||
        device->memory_allocation_count >= osvgpu_max_memory_allocations ||
        device->allocated_memory_bytes > osvgpu_memory_heap_bytes ||
        committed > osvgpu_memory_heap_bytes - device->allocated_memory_bytes) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return tearing_down ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    // Reserve both advertised limits before invoking reentrant user callbacks.
    ++device->memory_allocation_count;
    device->allocated_memory_bytes += committed;
    osvgpu_process_memory_bytes += committed;
    ++device->memory_operations_in_flight;
    ReleaseSRWLockExclusive(&device->sync_lock);

    auto *memory = allocate_vulkan_object<VkDeviceMemory_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!memory) {
        rollback_memory_reservation(device, committed);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult allocated = VK_SUCCESS;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (is_shared) allocated = allocate_shared_texture(device, shared, memory);
    else
#endif
    {
        memory->backing = VirtualAlloc(nullptr, static_cast<SIZE_T>(committed),
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!memory->backing) allocated = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (allocator) memory->allocator = *allocator;
    if (allocated != VK_SUCCESS) {
        release_memory_object(nullptr, memory, false, false);
        rollback_memory_reservation(device, committed);
        return allocated;
    }
    memory->owner = device;
    memory->owns_backing = memory->backing != nullptr;
    memory->size = info->allocationSize;
    memory->committed_size = committed;
    memory->priority = priority;
    memory->dedicated_buffer_generation = buffer_generation;
    memory->dedicated_image_serial = image_serial;

    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->memory_tearing_down) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        release_memory_object(nullptr, memory, false, false);
        rollback_memory_reservation(device, committed);
        return VK_ERROR_DEVICE_LOST;
    }
    memory->next = device->memories;
    device->memories = memory;
    *out = memory;
    if (device->memory_operations_in_flight)
        --device->memory_operations_in_flight;
    WakeAllConditionVariable(&device->sync_changed);
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static VkResult bind_buffer_storage(VkDevice device, VkBuffer buffer,
    VkDeviceMemory memory, VkDeviceSize offset, uint64_t image_serial)
{
    if (!device || !buffer || !memory || buffer->owner != device ||
        !buffer->live || buffer->destroy_requested || buffer->memory ||
        (offset & (osvgpu_page_bytes - 1)))
        return VK_ERROR_MEMORY_MAP_FAILED;
    VkDeviceSize requirements_size = 0;
    const bool large_image = image_serial && device->transfer &&
        device->transfer->backend.large_image_backing;
    if (!round_buffer_requirements(buffer->size, requirements_size,
            large_image && device->transfer->backend.full_cube_backing ? OSVGPU_FULL_CUBE_MAX_BYTES :
            large_image ? OSVGPU_LARGE_IMAGE_MAX_BYTES : buffer_capacity(device, buffer->usage)) ||
        offset > memory->size || requirements_size > memory->size - offset)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    AcquireSRWLockExclusive(&device->sync_lock);
    const bool wrong_dedicated_buffer = memory->dedicated_buffer_generation &&
        (image_serial || memory->dedicated_buffer_generation != buffer->generation || offset);
    const bool wrong_dedicated_image = memory->dedicated_image_serial &&
        memory->dedicated_image_serial != image_serial;
    if (device->memory_tearing_down || memory->owner != device || memory->freed ||
        wrong_dedicated_buffer || wrong_dedicated_image) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    if (memory->buffer_refs >= osvgpu_max_memory_allocations) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_TOO_MANY_OBJECTS;
    }
    ++memory->buffer_refs; // Holds backing through the unlocked WDDM call.
    ReleaseSRWLockExclusive(&device->sync_lock);

    const auto *base = static_cast<const unsigned char *>(memory->backing);
    void *backing = base ? const_cast<unsigned char *>(base + offset) : nullptr;
    D3DKMT_HANDLE allocation = 0;
    uint64_t gpu_address = 0;
    bool owned = false;
    const VkExtent2D extent = buffer->attachment_extent;
    const auto depth = buffer->depth_attachment_format ?
        depth_attachment_layout(buffer->depth_attachment_format, {extent.width, extent.height, 1},
            buffer->attachment_samples) :
        osvgpu_mip_level{};
    osvgpu_umd_resource_desc depth_desc{};
    depth_desc.width = extent.width;
    depth_desc.height = extent.height;
    depth_desc.pitch = depth.row_bytes;
    depth_desc.allocation_bytes = depth.bytes;
    depth_desc.format = buffer->depth_attachment_format;
    depth_desc.flags = buffer->attachment_samples == VK_SAMPLE_COUNT_4_BIT ?
        OSVGPU_UMD_RESOURCE_DEPTH_4X : OSVGPU_UMD_RESOURCE_DEPTH;
    NTSTATUS status;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (memory->shared_texture) {
        status = open_shared_texture(device->transfer->backend.device, memory->shared_texture,
            buffer, allocation);
        owned = buffer->shared_resource != 0;
    } else
#endif
    status = buffer->linear_array_layers ?
        osvgpu_create_wddm_array_buffer(device->transfer->backend.device, backing,
            static_cast<UINT>(requirements_size), buffer->linear_array_pitch,
            buffer->linear_array_layers, allocation, owned, transfer_calls()) :
        buffer->optimal_color_desc.format ?
        osvgpu_create_wddm_linear_allocation(device->transfer->backend.device, backing,
            buffer->optimal_color_desc, allocation, owned, transfer_calls()) :
        buffer->depth_attachment_format ?
        osvgpu_create_wddm_linear_allocation(device->transfer->backend.device, backing,
            depth_desc, allocation, owned, transfer_calls()) :
        buffer->attachment_samples == VK_SAMPLE_COUNT_4_BIT ?
        osvgpu_create_wddm_linear_allocation(device->transfer->backend.device, backing,
            rgba8_4x_attachment_desc(extent), allocation, owned, transfer_calls()) :
        extent.width ?
        osvgpu_create_wddm_rgba8_attachment(device->transfer->backend.device, backing,
            static_cast<UINT>(requirements_size), buffer->attachment_extent.width,
            buffer->attachment_extent.height, allocation, owned, transfer_calls()) :
        osvgpu_create_wddm_buffer(device->transfer->backend.device, backing, static_cast<UINT>(requirements_size), allocation, owned, transfer_calls(),
        &gpu_address, ((device->transfer->backend.spirv_extended &&
            (buffer->usage & (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT))) || (device->transfer->backend.d16_upload &&
            (buffer->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) ||
            (device->transfer->backend.d16_readback &&
                (buffer->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT))) ?
            static_cast<UINT>(buffer->size) : 0);
    if (buffer->attachment_extent.width)
        std::fprintf(stderr, "osvgpu graphics: attachment allocation NTSTATUS=0x%08lx\n",
            static_cast<unsigned long>(status));
    if (status != STATUS_SUCCESS || !owned || !allocation) {
        bool retained = false;
        if (owned) {
            const NTSTATUS cleanup = destroy_vulkan_buffer_backing(
                device->transfer->backend.device, buffer, allocation);
            if (cleanup != STATUS_SUCCESS) {
                AcquireSRWLockExclusive(&device->sync_lock);
                buffer->memory = memory;
                buffer->memory_offset = offset;
                buffer->allocation = allocation;
                buffer->gpu_address = gpu_address;
                buffer->destroy_requested = true;
                ReleaseSRWLockExclusive(&device->sync_lock);
                retained = true;
            }
        }
        if (!retained) release_memory_reference(device, memory, false);
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        if (!backing) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
#endif
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }

    AcquireSRWLockExclusive(&device->sync_lock);
    if (memory->owner != device || memory->freed || device->memory_tearing_down) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        const NTSTATUS cleanup = destroy_vulkan_buffer_backing(
            device->transfer->backend.device, buffer, allocation);
        if (cleanup != STATUS_SUCCESS) {
            AcquireSRWLockExclusive(&device->sync_lock);
            buffer->memory = memory;
            buffer->memory_offset = offset;
            buffer->allocation = allocation;
            buffer->gpu_address = gpu_address;
            buffer->destroy_requested = true;
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        release_memory_reference(device, memory, false);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    buffer->memory = memory;
    buffer->memory_offset = offset;
    buffer->allocation = allocation;
    buffer->gpu_address = gpu_address;
    apply_memory_priority_locked(device, buffer);
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL bind_buffer_memory(VkDevice device,
    VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
    return bind_buffer_storage(device, buffer, memory, offset, 0);
}


#ifdef OSVGPU_WDDM_FIXTURE
/* Validate the address returned by this allocation's WDDM descriptor. */
static bool checked_buffer_device_address(VkDevice device, VkBuffer buffer,
    VkDeviceAddress &address)
{
    address = 0;
    if (!device || !buffer || buffer->owner != device || !buffer->live ||
        buffer->destroy_requested || !buffer->memory || buffer->memory->owner != device ||
        buffer->memory->freed || !buffer->allocation || !buffer->gpu_address ||
        (buffer->gpu_address & (osvgpu_page_bytes - 1u)))
        return false;
    if (buffer->size > UINT64_MAX - buffer->gpu_address) return false;
    /* The WDDM allocation is created over memory->backing + memoryOffset,
     * so its returned VA already points at the first byte of this buffer. */
    address = buffer->gpu_address;
    return address != 0;
}
#endif

static VKAPI_ATTR void VKAPI_CALL free_memory(VkDevice device, VkDeviceMemory memory,
    const VkAllocationCallbacks *)
{
    if (!device || !memory) return;
    bool dispose = false;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (memory->owner != device || memory->freed) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    memory->freed = true;
    memory->mapped = false;
    memory->mapped_offset = memory->mapped_size = 0;
    if (device->memory_allocation_count) --device->memory_allocation_count;
    dispose = detach_memory_if_unused_locked(device, memory);
    if (dispose) ++device->memory_operations_in_flight;
    ReleaseSRWLockExclusive(&device->sync_lock);
    if (dispose) release_memory_object(device, memory, true, true);
}

static VKAPI_ATTR VkResult VKAPI_CALL map_memory(VkDevice device, VkDeviceMemory memory,
    VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void **out)
{
    if (!out) return VK_ERROR_MEMORY_MAP_FAILED;
    *out = nullptr;
    if (!device || !memory) return VK_ERROR_MEMORY_MAP_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (memory->owner != device || memory->freed || memory->mapped || flags ||
        !memory->backing || offset >= memory->size || !size) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    const VkDeviceSize resolved = size == VK_WHOLE_SIZE ? memory->size - offset : size;
    if (!resolved || resolved > memory->size - offset) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    memory->mapped = true;
    memory->mapped_offset = offset;
    memory->mapped_size = resolved;
    *out = static_cast<unsigned char *>(memory->backing) + offset;
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL unmap_memory(VkDevice device, VkDeviceMemory memory)
{
    if (!device || !memory) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (memory->owner == device && memory->mapped) {
        memory->mapped = false;
        memory->mapped_offset = memory->mapped_size = 0;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
}

static VkResult validate_mapped_ranges(VkDevice device, uint32_t count,
    const VkMappedMemoryRange *ranges)
{
    if (count && !ranges) return VK_ERROR_MEMORY_MAP_FAILED;
    AcquireSRWLockShared(&device->sync_lock);
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &range = ranges[i];
        if (range.sType != VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE ||
            !range.memory || range.memory->owner != device || range.memory->freed ||
            !range.memory->mapped || range.offset > range.memory->size) {
            result = VK_ERROR_MEMORY_MAP_FAILED;
            break;
        }
        const VkDeviceSize mapped_end = range.memory->mapped_offset + range.memory->mapped_size;
        const VkDeviceSize size = range.size != VK_WHOLE_SIZE ? range.size :
            (range.offset < mapped_end ? mapped_end - range.offset : 0);
        if (!size || size > range.memory->size - range.offset ||
            range.offset < range.memory->mapped_offset || range.offset > mapped_end ||
            size > mapped_end - range.offset) {
            result = VK_ERROR_MEMORY_MAP_FAILED;
            break;
        }
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL flush_mapped_ranges(VkDevice device,
    uint32_t count, const VkMappedMemoryRange *ranges)
{
    if (!device) return VK_ERROR_MEMORY_MAP_FAILED;
    return validate_mapped_ranges(device, count, ranges);
}

static VKAPI_ATTR VkResult VKAPI_CALL invalidate_mapped_ranges(VkDevice device,
    uint32_t count, const VkMappedMemoryRange *ranges)
{
    if (!device) return VK_ERROR_MEMORY_MAP_FAILED;
    return validate_mapped_ranges(device, count, ranges);
}

static VKAPI_ATTR void VKAPI_CALL destroy_buffer(VkDevice device, VkBuffer buffer,
    const VkAllocationCallbacks *)
{
    if (!device || !buffer) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (buffer->owner != device || !buffer->live || buffer->destroy_requested ||
        buffer->destroying || buffer->view_refs) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    if (buffer->pending_uses) {
        buffer->destroy_requested = true;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    buffer->destroying = true;
    const D3DKMT_HANDLE allocation = buffer->allocation;
    ReleaseSRWLockExclusive(&device->sync_lock);
    if (allocation) {
        const NTSTATUS status = destroy_vulkan_buffer_backing(
            device->transfer->backend.device, buffer, allocation);
        if (status != STATUS_SUCCESS) {
            AcquireSRWLockExclusive(&device->sync_lock);
            buffer->destroy_requested = true;
            buffer->destroying = false;
            ReleaseSRWLockExclusive(&device->sync_lock);
            return;
        }
    }
    unlink_buffer(device, buffer);
    AcquireSRWLockExclusive(&device->sync_lock);
    if (buffer->allocation == allocation) {
        buffer->allocation = 0;
    }
    buffer->live = false;
    buffer->destroying = false;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_BUFFER,
        debug_utils_handle_key(buffer));
    release_buffer_object(buffer);
}

static void unlink_image(VkDevice device, VkImage image)
{
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->images;
    while (*link && *link != image) link = &(*link)->next;
    if (*link == image) *link = image->next;
    image->next = nullptr;
    ReleaseSRWLockExclusive(&device->sync_lock);
}

static void finish_destroy_image(VkDevice device, VkImage image)
{
    AcquireSRWLockExclusive(&device->sync_lock);
    if (image->pending_uses) {
        image->destroy_requested = true;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    orphan_image_views(image);
    ReleaseSRWLockExclusive(&device->sync_lock);
    unlink_image(device, image);
    if (auto *tiled = image->tiled_color) {
        if (tiled->allocation && osvgpu_destroy_wddm_buffer(device->transfer->backend.device,
                tiled->allocation, transfer_calls()) != STATUS_SUCCESS)
            defer_staging_destroy(device->transfer, tiled);
        else {
            if (tiled->backing) VirtualFree(tiled->backing, 0, MEM_RELEASE);
            std::free(tiled);
        }
    }
    if (image->storage) {
        VkDeviceMemory memory = image->memory;
        destroy_buffer(device, image->storage, nullptr);
        if (image->additional_attachment_layers) {
            for (uint32_t layer = 1; layer < image->array_layers; ++layer)
                destroy_buffer(device, image->additional_attachment_layers[layer - 1], nullptr);
            free_vulkan_array(image->additional_attachment_layers, image->allocator);
        }
        release_memory_reference(device, memory, true);
    }
    image->live = false;
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_IMAGE,
        debug_utils_handle_key(image));
    const VkAllocationCallbacks allocator = image->allocator;
    free_vulkan_object(image, allocator);
}

static VKAPI_ATTR void VKAPI_CALL destroy_image(VkDevice device, VkImage image,
    const VkAllocationCallbacks *)
{
    if (!device || !image) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (image->owner != device || !image->live || image->destroying) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
#ifdef OSVGPU_GDI_PRESENT
    if (image->swapchain_owned) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
#endif
    if (image->pending_uses) {
        image->destroy_requested = true;
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    image->destroying = true;
    ReleaseSRWLockExclusive(&device->sync_lock);
    finish_destroy_image(device, image);
}

static void retry_device_image_destroys(VkDevice device)
{
    VkImage candidates = VK_NULL_HANDLE;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (VkImage image = device->images; image; image = image->next) {
        if (!image->destroy_requested || image->pending_uses || image->destroying)
            continue;
        image->destroying = true;
        image->retry_next = candidates;
        candidates = image;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (candidates) {
        VkImage image = candidates;
        candidates = image->retry_next;
        image->retry_next = VK_NULL_HANDLE;
        finish_destroy_image(device, image);
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL create_command_pool(VkDevice device,
    const VkCommandPoolCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkCommandPool *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO ||
        info->pNext || (info->flags & ~(VK_COMMAND_POOL_CREATE_TRANSIENT_BIT |
            VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT)) ||
        info->queueFamilyIndex || !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *pool = allocate_vulkan_object<VkCommandPool_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!pool) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pool->owner = device;
    pool->live = true;
    pool->flags = info->flags;
    if (allocator) pool->allocator = *allocator;
    AcquireSRWLockExclusive(&device->command_pool_lock);
    pool->next = device->command_pools;
    device->command_pools = pool;
    ReleaseSRWLockExclusive(&device->command_pool_lock);
    *out = pool;
    return VK_SUCCESS;
}

// Call with command_pool_lock held.
static bool command_buffer_executes(const VkCommandBuffer_T &primary,
    VkCommandBuffer secondary)
{
    for (const VkRecordedCommand *command = primary.executes; command;
         command = command->next_execute)
        for (uint32_t i = 0; i < command->secondary_count; ++i)
            if (command->secondary_buffers[i] == secondary) return true;
    return false;
}

// Secondary handles are retained by recorded execute commands. Resetting,
// re-recording, or freeing a secondary invalidates every recording that refers
// to it. Scan the device's live pools so the relation remains safe across pools.
static void invalidate_secondary_dependents(VkDevice device, VkCommandBuffer secondary,
    VkCommandBuffer except = VK_NULL_HANDLE)
{
    if (!device || !secondary) return;
    AcquireSRWLockShared(&device->command_pool_lock);
    for (VkCommandPool pool = device->command_pools; pool; pool = pool->next) {
        for (VkCommandBuffer primary = pool->buffers; primary; primary = primary->next) {
            if (primary == secondary || primary == except ||
                primary->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
                !command_buffer_executes(*primary, secondary)) continue;
            // Only a recording or executable buffer becomes invalid.
            osvgpu_command_state observed = primary->state;
            while ((observed == osvgpu_command_state::recording ||
                    observed == osvgpu_command_state::executable) &&
                !primary->state.compare_exchange_weak(observed,
                    osvgpu_command_state::invalid)) {}
        }
    }
    ReleaseSRWLockShared(&device->command_pool_lock);
}

static VKAPI_ATTR void VKAPI_CALL destroy_command_pool(VkDevice device,
    VkCommandPool pool, const VkAllocationCallbacks *)
{
    if (!device || !pool || pool->owner != device || !pool->live) return;
    AcquireSRWLockExclusive(&device->command_pool_lock);
    auto **pool_link = &device->command_pools;
    while (*pool_link && *pool_link != pool) pool_link = &(*pool_link)->next;
    const bool listed = *pool_link == pool;
    if (listed) *pool_link = pool->next;
    ReleaseSRWLockExclusive(&device->command_pool_lock);
    if (!listed) return;
    VkCommandBuffer buffer = pool->buffers;
    while (buffer) {
        VkCommandBuffer next = buffer->next;
        debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
            debug_utils_handle_key(buffer));
        if (buffer->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
            invalidate_secondary_dependents(device, buffer);
        free_recorded_commands(buffer);
        free_vulkan_object(buffer, pool->allocator);
        buffer = next;
    }
    pool->live = false;
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_COMMAND_POOL,
        debug_utils_handle_key(pool));
    free_vulkan_object(pool, pool->allocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL allocate_command_buffers(VkDevice device,
    const VkCommandBufferAllocateInfo *info, VkCommandBuffer *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    if (info && info->commandBufferCount)
        for (uint32_t i = 0; i < info->commandBufferCount; ++i) out[i] = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO ||
        info->pNext || !info->commandPool || info->commandPool->owner != device ||
        !info->commandPool->live ||
        (info->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY &&
            info->level != VK_COMMAND_BUFFER_LEVEL_SECONDARY) ||
        !info->commandBufferCount)
        return VK_ERROR_INITIALIZATION_FAILED;
    VkCommandPool pool = info->commandPool;
    uint32_t allocated = 0;
    for (; allocated < info->commandBufferCount; ++allocated) {
        // The command buffer object keeps the scope it had before recorded
        // storage moved to object scope; tests/test_vulkan_core_lifetime.cpp
        // identifies this allocation by it.
        void *storage = allocate_command_storage(pool, sizeof(VkCommandBuffer_T),
            alignof(VkCommandBuffer_T), VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
        if (!storage) break;
        auto *buffer = new (storage) VkCommandBuffer_T{};
        set_loader_magic_value(buffer);
        buffer->owner = device;
        buffer->pool = pool;
        buffer->live = true;
        buffer->level = info->level;
        buffer->state = osvgpu_command_state::initial;
        AcquireSRWLockExclusive(&device->command_pool_lock);
        buffer->next = pool->buffers;
        pool->buffers = buffer;
        ReleaseSRWLockExclusive(&device->command_pool_lock);
        out[allocated] = buffer;
    }
    if (allocated != info->commandBufferCount) {
        for (uint32_t i = 0; i < allocated; ++i) {
            VkCommandBuffer buffer = out[i];
            AcquireSRWLockExclusive(&device->command_pool_lock);
            auto **link = &pool->buffers;
            while (*link && *link != buffer) link = &(*link)->next;
            if (*link == buffer) *link = buffer->next;
            ReleaseSRWLockExclusive(&device->command_pool_lock);
            free_command_storage(pool, buffer);
            out[i] = VK_NULL_HANDLE;
        }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL free_command_buffers(VkDevice device,
    VkCommandPool pool, uint32_t count, const VkCommandBuffer *buffers)
{
    if (!device || !pool || pool->owner != device || !pool->live || !buffers)
        return;
    for (uint32_t i = 0; i < count; ++i) {
        VkCommandBuffer buffer = buffers[i];
        if (!buffer) continue;
        auto **link = &pool->buffers;
        while (*link && *link != buffer) link = &(*link)->next;
        if (*link != buffer) continue;
        if (buffer->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
            invalidate_secondary_dependents(device, buffer);
        AcquireSRWLockExclusive(&device->command_pool_lock);
        *link = buffer->next;
        ReleaseSRWLockExclusive(&device->command_pool_lock);
        debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
            debug_utils_handle_key(buffer));
        free_recorded_commands(buffer);
        free_vulkan_object(buffer, pool->allocator);
    }
}

// Reset command contents without changing the live handle or loader-owned
// dispatch prefix. This backend's successful submissions complete synchronously;
// Vulkan requires external host synchronization and no pending buffers here.
static void reset_recording(VkCommandBuffer_T &buffer)
{
    if (buffer.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
        invalidate_secondary_dependents(buffer.owner, &buffer);
    free_recorded_commands(&buffer);
    buffer.bad_command = false;
    buffer.recording_error = VK_SUCCESS;
    buffer.state = osvgpu_command_state::initial;
    buffer.usage = 0;
    buffer.submitted_once = false;
    std::memset(buffer.push_constant_stage_state, 0, sizeof(buffer.push_constant_stage_state));
    std::memset(buffer.push_constant_stage_valid, 0, sizeof(buffer.push_constant_stage_valid));
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_command_pool(VkDevice device,
    VkCommandPool pool, VkCommandPoolResetFlags flags)
{
    if (!device || !pool || pool->owner != device || !pool->live ||
        (flags & ~VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT))
        return VK_ERROR_UNKNOWN;
    for (VkCommandBuffer buffer = pool->buffers; buffer; buffer = buffer->next)
        reset_recording(*buffer);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL trim_command_pool_khr(VkDevice device,
    VkCommandPool pool, VkCommandPoolTrimFlagsKHR flags)
{
    if (!device || !pool || pool->owner != device || !pool->live || flags) return;
    // Recorded allocations are freed eagerly by reset/free; there is no cached
    // pool storage left for trimming in this implementation.
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_command_buffer(VkCommandBuffer buffer,
    VkCommandBufferResetFlags flags)
{
    if (!buffer || !buffer->live || !buffer->owner || !buffer->pool ||
        !buffer->pool->live ||
        !(buffer->pool->flags & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT) ||
        (flags & ~VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT))
        return VK_ERROR_UNKNOWN;
    reset_recording(*buffer);
    return VK_SUCCESS;
}

// The pNext chain of a secondary's inheritance structure. One structure is
// known, on a device with VK_EXT_conditional_rendering:
// VkCommandBufferInheritanceConditionalRenderingInfoEXT. Declaring
// conditionalRenderingEnable VK_FALSE is valid; VK_TRUE needs
// inheritedConditionalRendering, which is not offered (VUID 01977). A second
// copy, a loop and, as before, any other structure are refused.
static bool inheritance_chain_valid(VkDevice device, const void *next)
{
    bool seen = false;
    return walk_create_info_chain(next, [&](const VkBaseInStructure &node) {
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        if (node.sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO &&
            device_has_dynamic_rendering(device))
            return VK_SUCCESS;
#endif
        if (node.sType !=
                VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_CONDITIONAL_RENDERING_INFO_EXT ||
            !(device->draw_extensions & osvgpu_draw_ext_conditional) || seen ||
            reinterpret_cast<const VkCommandBufferInheritanceConditionalRenderingInfoEXT &>(
                node).conditionalRenderingEnable != VK_FALSE)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        seen = true;
        return VK_SUCCESS;
    }) == VK_SUCCESS;
}

static bool singleton_command_begin(VkDevice device, const void *next)
{
    if (!next) return true;
    const auto *group = static_cast<const VkDeviceGroupCommandBufferBeginInfo *>(next);
    return (osvgpu_device_api_version >= VK_API_VERSION_1_1 || device->device_group_enabled) &&
        group->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_COMMAND_BUFFER_BEGIN_INFO &&
        !group->pNext && group->deviceMask == 1;
}

// Secondary graphics command buffers inside a render pass (vulkan/subpasses.inc).
static bool graphics_inheritance(VkDevice device,
    const VkCommandBufferInheritanceInfo &info, osvgpu_graphics_inheritance &out);
static void start_inherited_recording(VkCommandBuffer buffer,
    const osvgpu_graphics_inheritance &inherit);
static void finish_inherited_recording(VkCommandBuffer buffer);
static bool admit_pass_execution(VkCommandBuffer primary, uint32_t count,
    const VkCommandBuffer *secondaries);

static VKAPI_ATTR VkResult VKAPI_CALL begin_command_buffer(VkCommandBuffer buffer,
    const VkCommandBufferBeginInfo *info)
{
    if (!buffer || !buffer->live || !info ||
        info->sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO ||
        !singleton_command_begin(buffer->owner, info->pNext) ||
        (info->flags & ~(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT |
            VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT |
            VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT)) ||
        ((info->flags & (VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT |
            VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT)) ==
            (VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT |
             VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) &&
            buffer->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY) ||
        (buffer->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY &&
            (!info->pInheritanceInfo ||
             info->pInheritanceInfo->sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO ||
             !inheritance_chain_valid(buffer->owner, info->pInheritanceInfo->pNext) ||
             info->pInheritanceInfo->occlusionQueryEnable ||
             info->pInheritanceInfo->queryFlags ||
             info->pInheritanceInfo->pipelineStatistics)) ||
        buffer->state == osvgpu_command_state::recording ||
        (buffer->state != osvgpu_command_state::initial &&
         !(buffer->pool->flags & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT)))
        return VK_ERROR_INITIALIZATION_FAILED;
    // The flag means nothing on a primary. A secondary may continue only a pass
    // that the graphics path can execute.
    osvgpu_graphics_inheritance inherit{};
    if (buffer->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY &&
        (info->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) &&
        !graphics_inheritance(buffer->owner, *info->pInheritanceInfo, inherit))
        return VK_ERROR_INITIALIZATION_FAILED;
    reset_recording(*buffer);
    buffer->usage = info->flags &
        ~static_cast<VkCommandBufferUsageFlags>(VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT);
    buffer->state = osvgpu_command_state::recording;
    if (inherit.active) start_inherited_recording(buffer, inherit);
    return VK_SUCCESS;
}

static osvgpu_command_class recorded_command_class(osvgpu_recorded_command_type type)
{
    switch (type) {
    case osvgpu_recorded_command_type::copy:
    case osvgpu_recorded_command_type::upload_d16:
    case osvgpu_recorded_command_type::readback_d16:
    case osvgpu_recorded_command_type::buffer_to_image:
    case osvgpu_recorded_command_type::image_to_buffer:
    case osvgpu_recorded_command_type::image_copy:
    case osvgpu_recorded_command_type::image_blit:
    case osvgpu_recorded_command_type::image_resolve:
    case osvgpu_recorded_command_type::clear_image:
    case osvgpu_recorded_command_type::clear_depth_image:
    case osvgpu_recorded_command_type::update:
    case osvgpu_recorded_command_type::fill:
    case osvgpu_recorded_command_type::set_event:
    case osvgpu_recorded_command_type::reset_event:
    case osvgpu_recorded_command_type::dispatch:
        return osvgpu_command_class::outside_pass;
    case osvgpu_recorded_command_type::barrier:
    case osvgpu_recorded_command_type::wait_events:
        return osvgpu_command_class::synchronization;
    case osvgpu_recorded_command_type::execute:
        return osvgpu_command_class::execute;
    default: // pipeline and descriptor binds, push constants and descriptors.
        // Also the graphics path's draw record: that path tracks its own render
        // pass and never creates a draw_state scope.
        return osvgpu_command_class::state;
    }
}

// Returns null without setting recording_error when the command is not admitted.
static VkRecordedCommand *allocate_recorded_command(VkCommandBuffer buffer,
    osvgpu_recorded_command_type type)
{
    if (!admit_command(buffer, recorded_command_class(type))) return nullptr;
    void *storage = allocate_command_storage(buffer->pool,
        sizeof(VkRecordedCommand), alignof(VkRecordedCommand));
    if (!storage) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return nullptr;
    }
    auto *command = new (storage) VkRecordedCommand{};
    command->type = type;
    auto **tail = &buffer->commands;
    while (*tail) tail = &(*tail)->next;
    *tail = command;
    return command;
}

// True if the records are only binds and push data. Any other record counts as
// an action or synchronization command. A secondary cannot itself record
// vkCmdExecuteCommands.
static bool records_state_only(const VkRecordedCommand *command)
{
    for (; command; command = command->next) {
        switch (command->type) {
        case osvgpu_recorded_command_type::push_constants:
        case osvgpu_recorded_command_type::push_descriptor_set:
        case osvgpu_recorded_command_type::bind_descriptor_sets:
        case osvgpu_recorded_command_type::bind_descriptor_buffers:
        case osvgpu_recorded_command_type::set_descriptor_buffer_offsets:
        case osvgpu_recorded_command_type::bind_pipeline:
            break;
        default:
            return false;
        }
    }
    return true;
}

// Runs one secondary against the caller's suspended rendering instance, if any.
// False if it may not be executed there: while an instance is suspended it must
// record binds and push data only, or begin by resuming that instance with the
// same contents (VUIDs vkCmdExecuteCommands-pCommandBuffers-06021 and 06022).
// suspended and pending become what the caller is left with.
static bool follow_secondary_suspension(VkCommandBuffer secondary, bool &suspended,
    osvgpu_render_scope &pending)
{
    const osvgpu_draw_state *inner = secondary->draw_state;
    const bool has_instance = inner && inner->render_work;
    if (suspended && !(has_instance
            ? inner->first_instance_resumes &&
                same_rendering_contents(pending, inner->first_instance)
            : records_state_only(secondary->commands)))
        return false;
    if (has_instance) {
        suspended = inner->suspended;
        pending = inner->suspended_scope;
    }
    return true;
}

#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
// VkRenderingInfo suspend/resume pairs must be contained in one submit batch.
static bool validate_dynamic_batch_buffer(VkCommandBuffer buffer, bool &suspended,
    osvgpu_render_scope &pending)
{
    const auto *state = buffer->draw_state;
    if (state && state->live_render_work && state->first_instance_resumes && !suspended)
        return false;
    return follow_secondary_suspension(buffer, suspended, pending);
}
#endif

static bool command_buffer_recording(VkCommandBuffer buffer)
{
    // Vulkan externally synchronizes the command buffer and its own pool.
    // Do not inspect other pools, which can be modified independently.
    return buffer && buffer->live && buffer->owner && buffer->pool &&
        buffer->pool->live && buffer->pool->owner == buffer->owner &&
        buffer->state == osvgpu_command_state::recording;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_bind_pipeline(VkCommandBuffer buffer,
    VkPipelineBindPoint bind_point, VkPipeline pipeline)
{
    if (!command_buffer_recording(buffer)) return;
    if ((bind_point != VK_PIPELINE_BIND_POINT_COMPUTE &&
        bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS) || !pipeline) {
        buffer->bad_command = true;
        return;
    }
    VkDevice device = buffer->owner;
#ifndef OSVGPU_WDDM_FIXTURE
    if (bind_point == VK_PIPELINE_BIND_POINT_COMPUTE && !compute_enabled(device)) {
        buffer->bad_command = true;
        return;
    }
#endif
    AcquireSRWLockExclusive(&device->sync_lock);
    VkPipeline found = find_pipeline(device, pipeline);
    const bool valid = found && !found->destroy_requested &&
        found->graphics == (bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS);
    ReleaseSRWLockExclusive(&device->sync_lock);
    if (!valid) {
        buffer->bad_command = true;
        return;
    }
    VkRecordedCommand *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::bind_pipeline);
    if (!command) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    found = find_pipeline(device, pipeline);
    if (!found || found->destroy_requested || found->recording_refs == UINT32_MAX) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        auto **link = &buffer->commands;
        while (*link && *link != command) link = &(*link)->next;
        if (*link == command) *link = command->next;
        command->~VkRecordedCommand();
        free_command_storage(buffer->pool, command);
        buffer->bad_command = true;
        return;
    }
    ++found->recording_refs;
    command->pipeline = found;
    command->bind_point = bind_point;
    // The command buffer is externally synchronized. Each static state
    // invalidates only its own dynamic value after a successful bind.
    if (found->graphics && raster_enabled(device))
        raster_bind_pipeline(buffer, found->raster);
    if (found->graphics && buffer->dynamic_state) {
        if (!found->dynamic_viewport) buffer->dynamic_state->viewport_mask = 0;
        if (!found->dynamic_scissor) buffer->dynamic_state->scissor_mask = 0;
        invalidate_restriction_dynamic_state(*buffer->dynamic_state, found->fragment);
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
}

// Records a dispatch with the compute pipeline and descriptors bound here, for
// direct and indirect dispatch. Null if the command is not admitted.
static VkRecordedCommand *record_compute_dispatch(VkCommandBuffer buffer)
{
    VkPipeline bound = VK_NULL_HANDLE;
    const VkRecordedCommand *descriptors = nullptr;
    for (VkRecordedCommand *item = buffer->commands; item; item = item->next) {
        if (item->bind_point != VK_PIPELINE_BIND_POINT_COMPUTE) continue;
        if (item->type == osvgpu_recorded_command_type::bind_pipeline)
            bound = item->pipeline;
        if (record_supplies_set_zero(*item))
            descriptors = item;
    }
    if (!bound) {
        buffer->bad_command = true;
        return nullptr;
    }
    auto *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::dispatch);
    if (!command) return nullptr;
    command->pipeline = bound;
    command->compute_descriptors = descriptors;
    return command;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_dispatch(VkCommandBuffer buffer,
    uint32_t group_x, uint32_t group_y, uint32_t group_z)
{
    if (!command_buffer_recording(buffer)) return;
    const bool enabled = compute_enabled(buffer->owner);
#ifndef OSVGPU_WDDM_FIXTURE
    if (!enabled) { buffer->bad_command = true; return; }
#endif
    (void)enabled;
    const uint32_t limit = compute_grid_enabled(buffer->owner) ?
        OSVGPU_COMPUTE_MAX_GROUP_COUNT : pinned_compute_group_count_limit;
    if (group_x > limit || group_y > limit || group_z > limit) {
        buffer->bad_command = true;
        return;
    }
    auto *command = record_compute_dispatch(buffer);
    if (!command) return;
    command->dispatch_x = group_x;
    command->dispatch_y = group_y;
    command->dispatch_z = group_z;
}

#include "vulkan/core11_device_group_commands.inc"
static VKAPI_ATTR void VKAPI_CALL cmd_dispatch_base(VkCommandBuffer buffer,
    uint32_t base_x, uint32_t base_y, uint32_t base_z,
    uint32_t group_x, uint32_t group_y, uint32_t group_z)
{
    if (!command_buffer_recording(buffer)) return;
    if (!base_x && !base_y && !base_z) {
        cmd_dispatch(buffer, group_x, group_y, group_z);
        return;
    }
    constexpr uint32_t limit = pinned_compute_group_count_limit;
    if (base_x > limit || base_y > limit ||
        base_z > limit || group_x > limit - base_x || group_y > limit - base_y ||
        group_z > limit - base_z) {
        buffer->bad_command = true;
        return;
    }
    auto *command = record_compute_dispatch(buffer);
    if (!command) return;
    const bool general = command->pipeline->compute_local[0] &&
        general_dispatch_base_enabled(buffer->owner);
    if ((!general && (!command->pipeline->compute_tiled || !compute_tiles_enabled(buffer->owner))) ||
        !command->pipeline->compute_dispatch_base) {
        buffer->bad_command = true;
        return;
    }
    command->dispatch_x = group_x;
    command->dispatch_y = group_y;
    command->dispatch_z = group_z;
    command->dispatch_base[0] = base_x;
    command->dispatch_base[1] = base_y;
    command->dispatch_base[2] = base_z;
}

#include "vulkan/spirv_push_layout.inc"

static VKAPI_ATTR void VKAPI_CALL cmd_push_constants(VkCommandBuffer buffer,
    VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset,
    uint32_t size, const void *values)
{
    if (!command_buffer_recording(buffer) || !layout || !values || !stages ||
        !size || (offset & 3u) || (size & 3u) || offset > 128 || size > 128 - offset ||
        !valid_core_shader_stages(stages)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    const auto owned_layout = find_pipeline_layout(buffer->owner, layout);
    osvgpu_graphics_push_layout graphics_layout{};
    bool covered = owned_layout && copy_graphics_push_layout(graphics_layout, *owned_layout);
    for (uint32_t byte = offset; covered && byte < offset + size; byte += 4) {
        VkShaderStageFlags covered_stages = 0;
        for (uint32_t i = 0; i < owned_layout->push_constant_range_count; ++i) {
            const auto &range = owned_layout->push_constant_ranges[i];
            if (byte >= range.offset && byte + 4 <= range.offset + range.size)
                covered_stages |= range.stageFlags;
        }
        if (covered_stages != stages) { covered = false; break; }
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!covered) { buffer->bad_command = true; return; }
    auto *payload = static_cast<uint8_t *>(allocate_command_storage(buffer->pool,
        size, alignof(uint32_t)));
    if (!payload) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(payload, values, size);
    auto *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::push_constants);
    if (!command) { free_command_storage(buffer->pool, payload); return; }
    command->push_stages = stages;
    command->push_offset = offset;
    command->push_size = size;
    command->push_data = payload;
    command->graphics_push_layout = graphics_layout;
}

#ifdef OSVGPU_WDDM_FIXTURE
static VKAPI_ATTR void VKAPI_CALL cmd_push_constants2(
    VkCommandBuffer buffer, const VkPushConstantsInfo *info)
{
    if (!command_buffer_recording(buffer)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    if (!info || info->sType != VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO || info->pNext) {
        buffer->bad_command = true;
        return;
    }
    // Reuse the legacy recorder so validation, range coverage and payload ownership
    // stay identical for both command forms.
    cmd_push_constants(buffer, info->layout, info->stageFlags, info->offset,
        info->size, info->pValues);
}

extern "C" void WINAPI osvgpu_vulkan_test_push_constants2_khr(
    VkCommandBuffer buffer, const VkPushConstantsInfo *info)
{ cmd_push_constants2(buffer, info); }

extern "C" void WINAPI osvgpu_vulkan_test_push_constants2_core(
    VkCommandBuffer buffer, const VkPushConstantsInfo *info)
{ cmd_push_constants2(buffer, info); }

#endif

#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_push_allocation_failure = -1;
extern "C" void osvgpu_vulkan_fixture_fail_push_allocation_after(int count)
{
    fixture_push_allocation_failure = count;
}
static bool fixture_fail_push_allocation()
{
    if (fixture_push_allocation_failure == 0) return true;
    if (fixture_push_allocation_failure > 0) --fixture_push_allocation_failure;
    return false;
}
#else
static bool fixture_fail_push_allocation() { return false; }
#endif

#include "vulkan/push_descriptors.inc"

static VKAPI_ATTR void VKAPI_CALL cmd_push_descriptor_set_common(VkCommandBuffer buffer,
    VkPipelineBindPoint bind_point, VkShaderStageFlags stage_flags,
    VkPipelineLayout pipeline_layout, uint32_t set_index,
    uint32_t write_count, const VkWriteDescriptorSet *writes)
{
    if (!command_buffer_recording(buffer)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    // Asked before any allocation: a null record below means host OOM.
    if (!admit_command(buffer, osvgpu_command_class::state)) return;
    bool valid = device_allows_push_descriptors(buffer->owner) &&
        (bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS ||
        bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) && pipeline_layout &&
        write_count && writes;
#ifndef OSVGPU_WDDM_FIXTURE
    // Each bind point needs the path that consumes its descriptors.
    valid = valid && (bind_point == VK_PIPELINE_BIND_POINT_COMPUTE ?
        compute_enabled(buffer->owner) :
        graphics_enabled(buffer->owner) &&
            buffer->owner->transfer->backend.spirv_graphics_uniform);
#endif
    uint64_t descriptor_count = 0;
    uint64_t payload_bytes = 0;
    uint64_t layout_generation = 0;
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    VkPipelineLayout found = valid ? find_pipeline_layout(buffer->owner,
        pipeline_layout) : VK_NULL_HANDLE;
    valid = valid && found && set_index < found->set_layout_count &&
        (found->set_layouts[set_index].flags &
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
    if (found) layout_generation = found->generation;
    uint64_t set_counts[osvgpu_descriptor_type_count]{};
    uint64_t set_descriptors = 0;
    size_t set_binding_units = 0;
    if (valid) {
        set_binding_units = descriptor_binding_storage_units(
            found->set_layouts[set_index].bindings,
            found->set_layouts[set_index].binding_count);
        valid = push_set_extent(found->set_layouts[set_index], set_counts,
            set_descriptors);
    }
    for (uint32_t i = 0; valid && i < write_count; ++i) {
        const auto &write = writes[i];
        size_t element_size = 0;
        const auto &set_layout = found->set_layouts[set_index];
        const bool image_type = write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        const bool texel_type = write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        // A SAMPLER push into an immutable binding takes its samplers from the
        // layout and pImageInfo is ignored: it is never read.
        const bool layout_sampler = write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER &&
            descriptor_immutable_sampler(set_layout.bindings, set_layout.binding_count,
                write.dstBinding, write.dstArrayElement, 0, write.descriptorType);
        if (write.sType != VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET || write.pNext ||
            !write.descriptorCount || !descriptor_payload_type(write.descriptorType,
                element_size) ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ||
            (image_type && !layout_sampler && !write.pImageInfo) ||
            (texel_type && !write.pTexelBufferView) ||
            (!image_type && !texel_type && !write.pBufferInfo)) {
            valid = false;
            break;
        }
        // The range lookup also keeps one write all immutable or all ordinary
        // (VUID-VkWriteDescriptorSet-descriptorCount-00318).
        for (uint32_t n = 0; n < write.descriptorCount; ++n) {
            uint32_t target_binding = 0, target_element = 0;
            if (!descriptor_range_binding(set_layout.bindings,
                    set_layout.binding_count, write.dstBinding, write.dstArrayElement,
                    n, write.descriptorType, target_binding, target_element)) {
                valid = false;
                break;
            }
#ifdef OSVGPU_RECORDING_FIXTURE
            if (!layout_sampler && !fixture_descriptor_reference_valid(buffer->owner,
                    write.descriptorType,
                    image_type ? static_cast<const void *>(write.pImageInfo + n)
                    : texel_type ? static_cast<const void *>(write.pTexelBufferView + n)
                        : static_cast<const void *>(write.pBufferInfo + n),
                    descriptor_immutable_sampler(set_layout.bindings,
                        set_layout.binding_count, write.dstBinding,
                        write.dstArrayElement, n, write.descriptorType) !=
                            VK_NULL_HANDLE)) {
                valid = false;
                break;
            }
#endif
        }
        const uint64_t alignment = alignof(osvgpu_descriptor_payload);
        payload_bytes = (payload_bytes + alignment - 1) & ~(alignment - 1);
        if (write.descriptorCount > UINT32_MAX - descriptor_count ||
            write.descriptorCount > (UINT64_MAX - payload_bytes) / element_size) {
            valid = false;
            break;
        }
        descriptor_count += write.descriptorCount;
        payload_bytes += static_cast<uint64_t>(write.descriptorCount) * element_size;
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!valid || payload_bytes > UINT32_MAX ||
        write_count > SIZE_MAX / sizeof(VkWriteDescriptorSet) ||
        descriptor_count > SIZE_MAX / sizeof(osvgpu_descriptor_payload)) {
        buffer->bad_command = true;
        return;
    }
    auto *saved_writes = fixture_fail_push_allocation() ? nullptr : static_cast<VkWriteDescriptorSet *>(allocate_command_storage(
        buffer->pool, static_cast<size_t>(write_count) * sizeof(VkWriteDescriptorSet),
        alignof(VkWriteDescriptorSet)));
    // The snapshot of the resulting set follows the saved payload bytes.
    const size_t alignment_mask = alignof(osvgpu_descriptor_payload) - 1;
    const size_t set_offset =
        (static_cast<size_t>(payload_bytes) + alignment_mask) & ~alignment_mask;
    auto *saved_payloads = fixture_fail_push_allocation() ? nullptr : static_cast<uint8_t *>(
        allocate_command_storage(buffer->pool,
            set_offset + push_set_bytes(set_binding_units, set_descriptors),
            alignof(osvgpu_descriptor_payload)));
    if (!saved_writes || !saved_payloads) {
        free_command_storage(buffer->pool, saved_writes);
        free_command_storage(buffer->pool, saved_payloads);
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(saved_writes, writes,
        static_cast<size_t>(write_count) * sizeof(VkWriteDescriptorSet));
    uint64_t payload_offset = 0;
    for (uint32_t i = 0; i < write_count; ++i) {
        auto &write = saved_writes[i];
        size_t element_size = 0;
        (void)descriptor_payload_type(write.descriptorType, element_size);
        const bool image_type = write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        const bool texel_type = write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        const void *source = image_type ? static_cast<const void *>(write.pImageInfo) :
            texel_type ? static_cast<const void *>(write.pTexelBufferView) :
                static_cast<const void *>(write.pBufferInfo);
        const uint64_t alignment = alignof(osvgpu_descriptor_payload);
        payload_offset = (payload_offset + alignment - 1) & ~(alignment - 1);
        auto *destination = saved_payloads + payload_offset;
        bool layout_sampler = false;
        if (write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER) {
            AcquireSRWLockShared(&buffer->owner->sync_lock);
            VkPipelineLayout current = find_pipeline_layout(buffer->owner, pipeline_layout);
            // A layout that changed meanwhile fails the dependency check; the
            // ignored pointer still must not be read.
            layout_sampler = !current || current->generation != layout_generation ||
                descriptor_immutable_sampler(current->set_layouts[set_index].bindings,
                    current->set_layouts[set_index].binding_count, write.dstBinding,
                    write.dstArrayElement, 0, write.descriptorType);
            ReleaseSRWLockShared(&buffer->owner->sync_lock);
        }
        const size_t bytes = static_cast<size_t>(write.descriptorCount) * element_size;
        if (layout_sampler) std::memset(destination, 0, bytes);
        else std::memcpy(destination, source, bytes);
        // A descriptor with an immutable sampler records that sampler: the
        // caller's sampler member is ignored.
        if (write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
            auto *images = reinterpret_cast<VkDescriptorImageInfo *>(destination);
            AcquireSRWLockShared(&buffer->owner->sync_lock);
            VkPipelineLayout current = find_pipeline_layout(buffer->owner, pipeline_layout);
            if (current && current->generation == layout_generation) {
                const auto &set_layout = current->set_layouts[set_index];
                for (uint32_t n = 0; n < write.descriptorCount; ++n) {
                    const VkSampler immutable = descriptor_immutable_sampler(
                        set_layout.bindings, set_layout.binding_count, write.dstBinding,
                        write.dstArrayElement, n, write.descriptorType);
                    if (immutable) images[n].sampler = immutable;
                }
            }
            ReleaseSRWLockShared(&buffer->owner->sync_lock);
        }
        write.dstSet = VK_NULL_HANDLE;
        write.pNext = nullptr;
        if (image_type) write.pImageInfo = reinterpret_cast<const VkDescriptorImageInfo *>(destination);
        else if (texel_type) write.pTexelBufferView = reinterpret_cast<const VkBufferView *>(destination);
        else write.pBufferInfo = reinterpret_cast<const VkDescriptorBufferInfo *>(destination);
        payload_offset += static_cast<uint64_t>(write.descriptorCount) * element_size;
    }
    // Read before this record joins the stream.
    const VkDescriptorSet_T *previous = previous_push_set(buffer, bind_point, set_index);
    VkDescriptorSet_T *push_set = nullptr;
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    VkPipelineLayout current_layout = find_pipeline_layout(buffer->owner, pipeline_layout);
    if (current_layout && current_layout->generation == layout_generation) {
        const auto &set_layout = current_layout->set_layouts[set_index];
        if (previous && !push_set_matches_layout(*previous, set_layout))
            previous = nullptr;
        push_set = fill_push_set(buffer->owner, saved_payloads + set_offset, set_layout,
            set_counts, set_descriptors, previous, saved_writes, write_count);
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    auto *command = fixture_fail_push_allocation() ? nullptr : allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::push_descriptor_set);
    if (!command) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        free_command_storage(buffer->pool, saved_writes);
        free_command_storage(buffer->pool, saved_payloads);
        return;
    }
    command->bind_point = bind_point;
    command->pipeline_layout = pipeline_layout;
    command->descriptor_layout_generation = layout_generation;
    command->descriptor_set = set_index;
    command->push_descriptor_write_count = write_count;
    command->push_descriptor_stage_flags = stage_flags;
    command->push_descriptor_writes = saved_writes;
    command->push_descriptor_payloads = saved_payloads;
    command->push_set = push_set;
    command->push_descriptor_payload_count = static_cast<size_t>(descriptor_count);
    command->push_descriptor_payload_bytes = static_cast<uint32_t>(payload_bytes);
}

static VKAPI_ATTR void VKAPI_CALL cmd_push_descriptor_set(VkCommandBuffer buffer,
    VkPipelineBindPoint bind_point, VkPipelineLayout pipeline_layout, uint32_t set_index,
    uint32_t write_count, const VkWriteDescriptorSet *writes)
{
    const VkShaderStageFlags stages = bind_point == VK_PIPELINE_BIND_POINT_COMPUTE ?
        VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_ALL_GRAPHICS;
    cmd_push_descriptor_set_common(buffer, bind_point, stages, pipeline_layout,
        set_index, write_count, writes);
}

#ifdef OSVGPU_WDDM_FIXTURE
static VKAPI_ATTR void VKAPI_CALL cmd_push_descriptor_set2(
    VkCommandBuffer buffer, const VkPushDescriptorSetInfo *info)
{
    if (!command_buffer_recording(buffer)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    const VkShaderStageFlags supported = VK_SHADER_STAGE_ALL_GRAPHICS |
        VK_SHADER_STAGE_COMPUTE_BIT;
    if (!info || info->sType != VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO ||
        info->pNext || !info->stageFlags || (info->stageFlags & ~supported) ||
        !info->layout || !info->descriptorWriteCount || !info->pDescriptorWrites) {
        buffer->bad_command = true;
        return;
    }
    const VkShaderStageFlags graphics = info->stageFlags & VK_SHADER_STAGE_ALL_GRAPHICS;
    const VkShaderStageFlags compute = info->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT;
    auto **tail = &buffer->commands;
    while (*tail) tail = &(*tail)->next;
    if (graphics)
        cmd_push_descriptor_set_common(buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            graphics, info->layout, info->set,
            info->descriptorWriteCount, info->pDescriptorWrites);
    if (compute && !buffer->bad_command)
        cmd_push_descriptor_set_common(buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            VK_SHADER_STAGE_COMPUTE_BIT, info->layout, info->set,
            info->descriptorWriteCount, info->pDescriptorWrites);
    if (buffer->bad_command) {
        while (*tail) {
            auto *command = *tail;
            *tail = command->next;
            free_command_storage(buffer->pool, command->push_descriptor_writes);
            free_command_storage(buffer->pool, command->push_descriptor_payloads);
            command->~VkRecordedCommand();
            free_command_storage(buffer->pool, command);
        }
    }
}

#endif

static VKAPI_ATTR void VKAPI_CALL cmd_push_descriptor_set_with_template(
    VkCommandBuffer buffer, VkDescriptorUpdateTemplate handle,
    VkPipelineLayout layout, uint32_t set, const void *data)
{
    if (!command_buffer_recording(buffer)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    auto *device = buffer->owner;
    VkDescriptorUpdateTemplateEntry *entries = nullptr;
    VkDescriptorSetLayoutBinding *bindings = nullptr;
    uint32_t entry_count = 0;
    uint32_t binding_count = 0;
    VkPipelineBindPoint bind_point = VK_PIPELINE_BIND_POINT_MAX_ENUM;
    bool valid = false;
    AcquireSRWLockShared(&device->sync_lock);
    VkDescriptorUpdateTemplate found_template = nullptr;
    for (auto item = device->descriptor_update_templates; item; item = item->next)
        if (item == handle) { found_template = item; break; }
    VkPipelineLayout target_layout = find_pipeline_layout(device, layout);
    VkPipelineLayout source_layout = found_template ?
        found_template->pipeline_layout : VK_NULL_HANDLE;
    valid = found_template && found_template->owner == device &&
        found_template->template_type == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR &&
        source_layout && target_layout && set == found_template->set &&
        descriptor_template_layout_compatible(source_layout, target_layout, set) &&
        (found_template->pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS ||
         found_template->pipeline_bind_point == VK_PIPELINE_BIND_POINT_COMPUTE);
    if (valid) {
        const auto &target_set = target_layout->set_layouts[set];
        valid = (target_set.flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) != 0;
        entry_count = found_template->entry_count;
        binding_count = target_set.binding_count;
        bind_point = found_template->pipeline_bind_point;
        if (valid && entry_count) {
            if (entry_count > SIZE_MAX / sizeof(*entries)) valid = false;
            else {
                entries = static_cast<VkDescriptorUpdateTemplateEntry *>(
                    std::malloc(static_cast<size_t>(entry_count) * sizeof(*entries)));
                if (!entries) valid = false;
                else std::memcpy(entries, found_template->entries,
                    static_cast<size_t>(entry_count) * sizeof(*entries));
            }
        }
        if (valid && binding_count) {
            if (binding_count > SIZE_MAX / sizeof(*bindings)) valid = false;
            else {
                bindings = static_cast<VkDescriptorSetLayoutBinding *>(
                    std::malloc(static_cast<size_t>(binding_count) * sizeof(*bindings)));
                if (!bindings) valid = false;
                // Shallow, as in update_descriptor_set_with_template.
                else std::memcpy(bindings, target_set.bindings,
                    static_cast<size_t>(binding_count) * sizeof(*bindings));
            }
        }
    }
    ReleaseSRWLockShared(&device->sync_lock);

    VkWriteDescriptorSet *writes = nullptr;
    uint32_t write_count = 0;
    if (valid)
        valid = decode_descriptor_template(entries, entry_count, bindings,
            binding_count, data, VK_NULL_HANDLE, &writes, &write_count);
    if (valid)
        cmd_push_descriptor_set(buffer, bind_point, layout, set, write_count, writes);
    else
        buffer->bad_command = true;
    std::free(writes);
    std::free(entries);
    std::free(bindings);
}

#ifdef OSVGPU_WDDM_FIXTURE
static VKAPI_ATTR void VKAPI_CALL cmd_push_descriptor_set_with_template2(
    VkCommandBuffer buffer, const VkPushDescriptorSetWithTemplateInfo *info)
{
    if (!command_buffer_recording(buffer)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    if (!info || info->sType !=
            VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_WITH_TEMPLATE_INFO || info->pNext) {
        buffer->bad_command = true;
        return;
    }
    cmd_push_descriptor_set_with_template(buffer, info->descriptorUpdateTemplate,
        info->layout, info->set, info->pData);
}

// Private fixture entry points exercise the recorder without advertising
// maintenance6 or Vulkan 1.4 commands through Vulkan dispatch.
extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_set2_khr(
    VkCommandBuffer buffer, const VkPushDescriptorSetInfo *info)
{ cmd_push_descriptor_set2(buffer, info); }

extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_set2_core(
    VkCommandBuffer buffer, const VkPushDescriptorSetInfo *info)
{ cmd_push_descriptor_set2(buffer, info); }

extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_template2_khr(
    VkCommandBuffer buffer, const VkPushDescriptorSetWithTemplateInfo *info)
{ cmd_push_descriptor_set_with_template2(buffer, info); }

extern "C" void WINAPI osvgpu_vulkan_test_push_descriptor_template2_core(
    VkCommandBuffer buffer, const VkPushDescriptorSetWithTemplateInfo *info)
{ cmd_push_descriptor_set_with_template2(buffer, info); }
#endif

// The caller holds device->sync_lock. Dynamic offsets are consumed in binding
// number order, then array element order, starting at index `next` for this set.
// Descriptors that were never written are not checked.
static bool dynamic_offsets_in_range(VkDevice device, VkDescriptorSet set,
    uint64_t next, uint32_t count, const uint32_t *offsets)
{
    uint64_t floor = 0;
    for (;;) {
        const VkDescriptorSetLayoutBinding *binding = nullptr;
        for (uint32_t i = 0; i < set->binding_count; ++i) {
            const auto &item = set->bindings[i];
            if ((item.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                    item.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) &&
                item.binding >= floor && (!binding || item.binding < binding->binding))
                binding = &item;
        }
        if (!binding) return true;
        floor = static_cast<uint64_t>(binding->binding) + 1;
        for (uint32_t element = 0; element < binding->descriptorCount; ++element, ++next) {
            uint64_t index = 0;
            if (next >= count ||
                !descriptor_payload_index(set, binding->binding, element, index))
                continue; // the total count is checked by the caller
            const VkDescriptorBufferInfo &info = set->payloads[index].buffer;
            VkBuffer target = device->owned_buffers;
            while (target && target != info.buffer) target = target->next;
            if (!target) continue;
            if (info.range == VK_WHOLE_SIZE) {
                if (offsets[next]) return false;
            } else if (info.offset > target->size ||
                info.range > target->size - info.offset ||
                offsets[next] > target->size - info.offset - info.range) {
                return false;
            }
        }
    }
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_bind_descriptor_sets(VkCommandBuffer buffer,
    VkPipelineBindPoint bind_point, VkPipelineLayout pipeline_layout, uint32_t first_set,
    uint32_t set_count, const VkDescriptorSet *sets, uint32_t dynamic_offset_count,
    const uint32_t *dynamic_offsets)
{
    if (!command_buffer_recording(buffer)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    bool valid = (bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS ||
        bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) && pipeline_layout &&
        set_count != 0 && set_count <= 4 && sets &&
        (dynamic_offset_count == 0 || dynamic_offsets);
#ifndef OSVGPU_WDDM_FIXTURE
    // Each bind point needs the path that consumes its descriptors.
    valid = valid && (bind_point == VK_PIPELINE_BIND_POINT_COMPUTE ?
        compute_enabled(buffer->owner) :
        graphics_enabled(buffer->owner) &&
            buffer->owner->transfer->backend.spirv_graphics_uniform);
#endif
    uint64_t set_generations[4]{};
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    VkPipelineLayout found_layout = valid ? find_pipeline_layout(buffer->owner,
        pipeline_layout) : VK_NULL_HANDLE;
    valid = valid && found_layout && first_set <= found_layout->set_layout_count &&
        set_count <= found_layout->set_layout_count - first_set;
    const uint64_t layout_generation = found_layout ? found_layout->generation : 0;
    uint64_t expected_dynamic_offsets = 0;
    uint64_t dynamic_alignment = 1;
    if (valid) {
        for (uint32_t i = 0; i < set_count; ++i) {
            VkDescriptorSet set = find_device_descriptor_set(buffer->owner, sets[i]);
            if (!set || !descriptor_set_layout_compatible(
                    found_layout->set_layouts[first_set + i], set)) {
                valid = false;
                break;
            }
            set_generations[i] = set->generation;
            if (!dynamic_offsets_in_range(buffer->owner, set, expected_dynamic_offsets,
                    dynamic_offset_count, dynamic_offsets)) {
                valid = false;
                break;
            }
            expected_dynamic_offsets += descriptor_dynamic_offset_count(set);
            const uint64_t set_alignment = descriptor_dynamic_offset_alignment(set);
            if (set_alignment > dynamic_alignment) dynamic_alignment = set_alignment;
            if (expected_dynamic_offsets > UINT32_MAX) {
                valid = false;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    valid = valid && expected_dynamic_offsets == dynamic_offset_count;
    for (uint32_t i = 0; valid && i < dynamic_offset_count; ++i)
        valid = (dynamic_offsets[i] % dynamic_alignment) == 0;
    if (!valid) {
        buffer->bad_command = true;
        return;
    }
    auto *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::bind_descriptor_sets);
    if (!command) return;
    command->bind_point = bind_point;
    command->pipeline_layout = pipeline_layout;
    command->descriptor_layout_generation = layout_generation;
    std::memcpy(command->descriptor_set_generations, set_generations,
        sizeof(set_generations));
    command->first_set = first_set;
    command->descriptor_set_count = set_count;
    command->dynamic_offset_count = dynamic_offset_count;
    if (set_count) {
        command->descriptor_sets = static_cast<VkDescriptorSet *>(allocate_command_storage(
            buffer->pool, static_cast<size_t>(set_count) * sizeof(VkDescriptorSet),
            alignof(VkDescriptorSet)));
        if (!command->descriptor_sets) {
            buffer->bad_command = true;
            buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        std::memcpy(command->descriptor_sets, sets,
            static_cast<size_t>(set_count) * sizeof(VkDescriptorSet));
    }
    if (dynamic_offset_count) {
        command->dynamic_offsets = static_cast<uint32_t *>(allocate_command_storage(
            buffer->pool, static_cast<size_t>(dynamic_offset_count) * sizeof(uint32_t),
            alignof(uint32_t)));
        if (!command->dynamic_offsets) {
            buffer->bad_command = true;
            buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        std::memcpy(command->dynamic_offsets, dynamic_offsets,
            static_cast<size_t>(dynamic_offset_count) * sizeof(uint32_t));
    }
}

// VK_KHR_maintenance6 / Vulkan 1.4 selects pipeline bind points by shader
// stage. Reuse the legacy recorder for validation and snapshots, and make the
// selected graphics/compute records one transaction.
static VKAPI_ATTR void VKAPI_CALL cmd_bind_descriptor_sets2(
    VkCommandBuffer buffer, const VkBindDescriptorSetsInfo *info)
{
    if (!command_buffer_recording(buffer)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    const VkShaderStageFlags supported = VK_SHADER_STAGE_ALL_GRAPHICS |
        VK_SHADER_STAGE_COMPUTE_BIT;
    if (!info || info->sType != VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO ||
        info->pNext || !info->stageFlags || (info->stageFlags & ~supported)) {
        buffer->bad_command = true;
        return;
    }
    auto **tail = &buffer->commands;
    while (*tail) tail = &(*tail)->next;
    const bool was_bad = buffer->bad_command;
    const VkResult previous_error = buffer->recording_error;
    const VkShaderStageFlags graphics = info->stageFlags & VK_SHADER_STAGE_ALL_GRAPHICS;
    const VkShaderStageFlags compute = info->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT;
    if (graphics)
        cmd_bind_descriptor_sets(buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            info->layout, info->firstSet, info->descriptorSetCount,
            info->pDescriptorSets, info->dynamicOffsetCount, info->pDynamicOffsets);
    if (compute && !buffer->bad_command)
        cmd_bind_descriptor_sets(buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            info->layout, info->firstSet, info->descriptorSetCount,
            info->pDescriptorSets, info->dynamicOffsetCount, info->pDynamicOffsets);
    if (buffer->bad_command) {
        while (*tail) {
            auto *command = *tail;
            *tail = command->next;
            free_command_storage(buffer->pool, command->descriptor_sets);
            free_command_storage(buffer->pool, command->dynamic_offsets);
            command->~VkRecordedCommand();
            free_command_storage(buffer->pool, command);
        }
    }
    if (was_bad) buffer->bad_command = true;
    if (previous_error != VK_SUCCESS) buffer->recording_error = previous_error;
}

// Private fixture calls keep maintenance6 and Vulkan 1.4 unadvertised.
extern "C" void WINAPI osvgpu_vulkan_test_bind_descriptor_sets2_khr(
    VkCommandBuffer buffer, const VkBindDescriptorSetsInfo *info)
{ cmd_bind_descriptor_sets2(buffer, info); }

extern "C" void WINAPI osvgpu_vulkan_test_bind_descriptor_sets2_core(
    VkCommandBuffer buffer, const VkBindDescriptorSetsInfo *info)
{ cmd_bind_descriptor_sets2(buffer, info); }

#include "vulkan/dynamic_state.inc"
#include "vulkan/draw_recording.inc"

static void record_pass_execution(VkCommandBuffer primary, VkRecordedCommand &execute);

static VKAPI_ATTR void VKAPI_CALL cmd_execute_commands(VkCommandBuffer primary,
    uint32_t count, const VkCommandBuffer *secondaries)
{
    if (!command_buffer_recording(primary) || primary->conditional ||
        primary->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY || !count || !secondaries) {
        if (primary && primary->state == osvgpu_command_state::recording)
            primary->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        VkCommandBuffer secondary = secondaries[i];
        if (!secondary || !secondary->live || secondary->owner != primary->owner ||
            !secondary->pool || !secondary->pool->live ||
            secondary->pool->owner != primary->owner ||
            secondary->level != VK_COMMAND_BUFFER_LEVEL_SECONDARY ||
            secondary->state != osvgpu_command_state::executable ||
            (secondary->usage & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT &&
                secondary->submitted_once)) {
            primary->bad_command = true;
            return;
        }
        if (!(secondary->usage & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT)) {
            for (uint32_t j = 0; j < i; ++j)
                if (secondaries[j] == secondary) {
                    primary->bad_command = true;
                    return;
                }
        }
    }
    if (!admit_pass_execution(primary, count, secondaries)) {
        primary->bad_command = true;
        return;
    }
    // The secondaries run in order: each may suspend or resume an instance.
    bool suspended = primary->draw_state && primary->draw_state->suspended;
    osvgpu_render_scope pending{};
    if (suspended) pending = primary->draw_state->suspended_scope;
    for (uint32_t i = 0; i < count; ++i)
        if (!follow_secondary_suspension(secondaries[i], suspended, pending)) {
            reject_draw_command(primary);
            return;
        }
    // Storage for a suspension the primary did not have before. A primary
    // without draw state has no scope, so admission cannot refuse it.
    if (suspended && !writable_draw_state(primary)) return;
    auto *command = allocate_recorded_command(primary,
        osvgpu_recorded_command_type::execute);
    if (!command) return;
    const size_t bytes = static_cast<size_t>(count) * sizeof(VkCommandBuffer);
    command->secondary_buffers = static_cast<VkCommandBuffer *>(allocate_command_storage(
        primary->pool, bytes, alignof(VkCommandBuffer)));
    if (!command->secondary_buffers) {
        auto **link = &primary->commands;
        while (*link && *link != command) link = &(*link)->next;
        if (*link == command) *link = command->next;
        command->~VkRecordedCommand();
        free_command_storage(primary->pool, command);
        primary->bad_command = true;
        primary->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(command->secondary_buffers, secondaries, bytes);
    command->secondary_count = count;
    record_pass_execution(primary, *command);
    // Publish the complete record to the cross-pool scan.
    AcquireSRWLockExclusive(&primary->owner->command_pool_lock);
    command->next_execute = primary->executes;
    primary->executes = command;
    ReleaseSRWLockExclusive(&primary->owner->command_pool_lock);
    discard_draw_bindings(primary);
    if (primary->draw_state) {
        primary->draw_state->suspended = suspended;
        if (suspended) primary->draw_state->suspended_scope = pending;
    }
    for (uint32_t i = 0; i < count; ++i)
        if (!(secondaries[i]->usage & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT))
            invalidate_secondary_dependents(primary->owner, secondaries[i], primary);
    // Secondary execution invalidates bindings and dynamic state. Render-pass
    // scope and the work already recorded in it remain intact.
    primary->graphics_vertices = nullptr;
    primary->graphics_binding = {};
    primary->graphics_indices = nullptr;
    primary->graphics_index_offset = 0;
    primary->graphics_index_element_bytes = 0;
    discard_dynamic_state(primary);
}

static bool copy_backing_ranges_overlap(VkBuffer source, VkBuffer destination,
    uint32_t count, const VkBufferCopy *regions)
{
    if (!source->memory || source->memory != destination->memory)
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        const VkDeviceSize source_begin = source->memory_offset + regions[i].srcOffset;
        for (uint32_t j = 0; j < count; ++j) {
            const VkDeviceSize destination_begin =
                destination->memory_offset + regions[j].dstOffset;
            if (source_begin < destination_begin + regions[j].size &&
                destination_begin < source_begin + regions[i].size)
                return true;
        }
    }
    return false;
}

#include "vulkan/transfer_identity.inc"

static void record_copy_buffer(VkCommandBuffer buffer, VkBuffer source,
    VkBuffer destination, uint32_t count, const VkBufferCopy *regions)
{
    if (!command_buffer_recording(buffer) ||
        !source || !destination || !regions || !count || source->owner != buffer->owner ||
        destination->owner != buffer->owner || !source->live || !destination->live ||
        source->destroy_requested || destination->destroy_requested ||
        !(source->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        !(destination->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &region = regions[i];
        if (!region.size || region.srcOffset >= source->size ||
            region.dstOffset >= destination->size ||
            region.size > source->size - region.srcOffset ||
            region.size > destination->size - region.dstOffset) {
            buffer->bad_command = true;
            return;
        }
        for (uint32_t j = 0; j < i; ++j) {
            const auto &prior = regions[j];
            if (region.dstOffset < prior.dstOffset + prior.size &&
                prior.dstOffset < region.dstOffset + region.size) {
                buffer->bad_command = true;
                return;
            }
        }
    }
    if (copy_backing_ranges_overlap(source, destination, count, regions)) {
        buffer->bad_command = true;
        return;
    }
    if (count > SIZE_MAX / sizeof(VkBufferCopy)) {
        buffer->bad_command = true;
        return;
    }
    auto *saved_regions = static_cast<VkBufferCopy *>(allocate_command_storage(
        buffer->pool, static_cast<size_t>(count) * sizeof(VkBufferCopy),
        alignof(VkBufferCopy)));
    if (!saved_regions) {
        free_command_storage(buffer->pool, saved_regions);
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(saved_regions, regions, static_cast<size_t>(count) * sizeof(VkBufferCopy));
    auto *record = allocate_recorded_command(buffer, osvgpu_recorded_command_type::copy);
    if (!record) {
        free_command_storage(buffer->pool, saved_regions);
        return;
    }
    record->source = source;
    record->destination = destination;
    record->region_count = count;
    record->regions = saved_regions;
    remember_transfer_objects(record);
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_buffer(VkCommandBuffer buffer,
    VkBuffer source, VkBuffer destination, uint32_t count, const VkBufferCopy *regions)
{
    record_copy_buffer(buffer, source, destination, count, regions);
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_buffer2(VkCommandBuffer buffer,
    const VkCopyBufferInfo2 *info)
{
    if (!command_buffer_recording(buffer)) return;
    // Nothing this device offers extends the *2 copy structures or their
    // regions, so every node of their chains is skipped.
    if (!info || info->sType != VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2 ||
        !skip_create_info_chain(info->pNext) ||
        (info->regionCount && !info->pRegions)) {
        buffer->bad_command = true;
        return;
    }
    if (!info->regionCount) return;
    if (info->regionCount > SIZE_MAX / sizeof(VkBufferCopy)) {
        buffer->bad_command = true;
        return;
    }
    auto *regions = static_cast<VkBufferCopy *>(allocate_command_storage(
        buffer->pool, static_cast<size_t>(info->regionCount) * sizeof(VkBufferCopy),
        alignof(VkBufferCopy)));
    if (!regions) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &region = info->pRegions[i];
        if (region.sType != VK_STRUCTURE_TYPE_BUFFER_COPY_2 ||
            !skip_create_info_chain(region.pNext)) {
            free_command_storage(buffer->pool, regions);
            buffer->bad_command = true;
            return;
        }
        regions[i] = {region.srcOffset, region.dstOffset, region.size};
    }
    record_copy_buffer(buffer, info->srcBuffer, info->dstBuffer,
        info->regionCount, regions);
    free_command_storage(buffer->pool, regions);
}

#ifdef OSVGPU_WDDM_FIXTURE
// Internal fixture exports of the same recorder.
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_buffer2(VkCommandBuffer buffer,
    const VkCopyBufferInfo2 *info)
{ cmd_copy_buffer2(buffer, info); }

extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_buffer2_khr(VkCommandBuffer buffer,
    const VkCopyBufferInfo2 *info)
{ cmd_copy_buffer2(buffer, info); }
#endif

#include "vulkan/fragment_restriction.inc"
// Submission bookkeeping, defined later: one entry per image layer.
static osvgpu_submission_layout *submission_layout(osvgpu_submission &submission, VkImage image,
    uint32_t layer = 0);
#include "vulkan/spirv_sampled.inc"
#include "vulkan/output_state.inc"
#include "vulkan/pipeline_introspection.inc"
#include "vulkan/raster_state.inc"
#include "vulkan/spirv_graphics.inc"
#include "vulkan/clear_depth_stencil.inc"

static bool valid_copy_image_layout(VkImageLayout layout)
{
    return layout == VK_IMAGE_LAYOUT_GENERAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
}

static bool linear_graphics_attachment(VkImage image)
{
    return image->graphics_id && !image->optimal_color_layout.count;
}

[[maybe_unused]] static bool valid_r8_subresource(const VkImageSubresourceLayers &subresource)
{
    return subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
        subresource.mipLevel == 0 && subresource.baseArrayLayer == 0 &&
        subresource.layerCount == 1;
}

static bool valid_image_rectangle(VkImage image, int32_t x, int32_t y, int32_t z,
    const VkExtent3D &extent)
{
    return image && image->live && image->format != VK_FORMAT_D16_UNORM &&
        x >= 0 && y >= 0 && z == 0 && extent.width &&
        extent.height && extent.depth == 1 &&
        static_cast<uint32_t>(x) <= image->extent.width &&
        extent.width <= image->extent.width - static_cast<uint32_t>(x) &&
        static_cast<uint32_t>(y) <= image->extent.height &&
        extent.height <= image->extent.height - static_cast<uint32_t>(y);
}

static VkDeviceSize image_plane_pitch(VkImage image)
{
    return image->graphics_id && image->array_layers > 1 ? image->layer_stride : image->plane_pitch;
}

static uint32_t transfer_plane_count(const VkImageSubresourceLayers &layers, const VkExtent3D &extent)
{
    return extent.depth == 1 ? layers.layerCount : extent.depth;
}

static VkDeviceSize image_transfer_offset(VkImage image, const VkImageSubresourceLayers &layers,
    const VkOffset3D &offset)
{
    return (VkDeviceSize{layers.baseArrayLayer} + static_cast<uint32_t>(offset.z)) *
        image_plane_pitch(image) + static_cast<uint32_t>(offset.y) * image->row_pitch +
        static_cast<uint32_t>(offset.x) * VkDeviceSize{transfer_texel_bytes(image)};
}

static bool valid_image_transfer_region(VkImage image, const VkImageSubresourceLayers &layers,
    const VkOffset3D &offset, const VkExtent3D &extent)
{
    if (image && image->optimal_color_layout.count) {
        if (!image->live || layers.mipLevel >= image->optimal_color_layout.count ||
            layers.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || !layers.layerCount ||
            layers.baseArrayLayer >= image->array_layers ||
            layers.layerCount > image->array_layers - layers.baseArrayLayer ||
            offset.x < 0 || offset.y < 0 || offset.z < 0 ||
            !extent.width || !extent.height || !extent.depth)
            return false;
        const auto &level = image->optimal_color_layout.levels[layers.mipLevel];
        const uint32_t depth = std::max(1u, image->extent.depth >> layers.mipLevel);
        const uint32_t x = static_cast<uint32_t>(offset.x), y = static_cast<uint32_t>(offset.y);
        const uint32_t z = static_cast<uint32_t>(offset.z);
        return x < level.width && extent.width <= level.width - x &&
            y < level.height && extent.height <= level.height - y &&
            z < depth && extent.depth <= depth - z;
    }
    return image && layers.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && !layers.mipLevel &&
        layers.layerCount && layers.baseArrayLayer < image->array_layers &&
        layers.layerCount <= image->array_layers - layers.baseArrayLayer &&
        offset.z >= 0 && extent.depth &&
        static_cast<uint32_t>(offset.z) < image->extent.depth &&
        extent.depth <= image->extent.depth - static_cast<uint32_t>(offset.z) &&
        valid_image_rectangle(image, offset.x, offset.y, 0, {extent.width, extent.height, 1});
}

static bool valid_buffer_image_region(VkBuffer buffer, VkImage image,
    const VkBufferImageCopy &region)
{
    if (!buffer || (image && image->graphics_id && region.imageSubresource.layerCount != 1) ||
        !valid_image_transfer_region(image, region.imageSubresource,
            region.imageOffset, region.imageExtent))
        return false;
    const VkDeviceSize texel = transfer_texel_bytes(image);
    if (!texel) return false;
    // bufferOffset is a multiple of the texel size, and also of four on a queue
    // that has neither graphics nor compute (VUID-vkCmdCopyBufferToImage-
    // commandBuffer-07737 and its image-to-buffer counterpart).
    if (region.bufferOffset % texel ||
        (!graphics_enabled(buffer->owner) && !compute_enabled(buffer->owner) &&
            (region.bufferOffset & 3u)))
        return false;
    const VkDeviceSize row_length = region.bufferRowLength ?
        region.bufferRowLength : region.imageExtent.width;
    const VkDeviceSize image_height = region.bufferImageHeight ?
        region.bufferImageHeight : region.imageExtent.height;
    if (row_length < region.imageExtent.width || image_height < region.imageExtent.height ||
        region.bufferOffset > buffer->size)
        return false;
    const VkDeviceSize available = (buffer->size - region.bufferOffset) / texel;
    if (region.imageExtent.width > available) return false;
    const VkDeviceSize rows = (available - region.imageExtent.width) / row_length;
    const VkDeviceSize trailing_rows = region.imageExtent.height - 1;
    return trailing_rows <= rows &&
        transfer_plane_count(region.imageSubresource, region.imageExtent) - 1 <=
            (rows - trailing_rows) / image_height;
}

#include "vulkan/transfer_d16.inc"

static void save_buffer_image_copy(VkCommandBuffer command_buffer,
    osvgpu_recorded_command_type type, VkBuffer buffer, VkImage image,
    VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions)
{
    const bool buffer_to_image = type == osvgpu_recorded_command_type::buffer_to_image;
    if (!command_buffer_recording(command_buffer) || !buffer || !image || !count || !regions ||
        buffer->owner != command_buffer->owner || image->owner != command_buffer->owner ||
        !buffer->live || buffer->destroy_requested || !image->live ||
        image->samples != VK_SAMPLE_COUNT_1_BIT ||
        !valid_copy_image_layout(layout) ||
        !(buffer->usage & (buffer_to_image ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT :
            VK_BUFFER_USAGE_TRANSFER_DST_BIT)) ||
        !(image->usage & (buffer_to_image ? VK_IMAGE_USAGE_TRANSFER_DST_BIT :
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) || count > SIZE_MAX / sizeof(VkBufferImageCopy)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    if (image->format == VK_FORMAT_D16_UNORM || image->format == VK_FORMAT_D24_UNORM_S8_UINT) {
        if (image->format == VK_FORMAT_D24_UNORM_S8_UINT) {
            for (uint32_t i = 0; i < count; ++i)
                record_d16_transfer(command_buffer, buffer, image, layout, 1, regions + i, !buffer_to_image);
        } else record_d16_transfer(command_buffer, buffer, image, layout, count, regions, !buffer_to_image);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!valid_buffer_image_region(buffer, image, regions[i])) {
            command_buffer->bad_command = true;
            return;
        }
    }
    const size_t bytes = static_cast<size_t>(count) * sizeof(VkBufferImageCopy);
    auto *saved = static_cast<VkBufferImageCopy *>(allocate_command_storage(
        command_buffer->pool, bytes, alignof(VkBufferImageCopy)));
    if (!saved) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(saved, regions, bytes);
    auto *command = allocate_recorded_command(command_buffer, type);
    if (!command) {
        free_command_storage(command_buffer->pool, saved);
        return;
    }
    command->region_count = count;
    command->image_regions = saved;
    command->image = image;
    command->image_layout = layout;
    if (buffer_to_image) command->source = buffer;
    else command->destination = buffer;
    remember_transfer_objects(command);
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_buffer_to_image(VkCommandBuffer command_buffer,
    VkBuffer source, VkImage destination, VkImageLayout layout, uint32_t count,
    const VkBufferImageCopy *regions)
{
    save_buffer_image_copy(command_buffer, osvgpu_recorded_command_type::buffer_to_image,
        source, destination, layout, count, regions);
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_image_to_buffer(VkCommandBuffer command_buffer,
    VkImage source, VkImageLayout layout, VkBuffer destination, uint32_t count,
    const VkBufferImageCopy *regions)
{
    save_buffer_image_copy(command_buffer, osvgpu_recorded_command_type::image_to_buffer,
        destination, source, layout, count, regions);
}

// vkCmdResolveImage and vkCmdResolveImage2KHR: box resolve of a 4x RGBA8 colour
// attachment by the miniport (WDDM command RGBA8_4X_RESOLVE). A destination
// with the colour attachment layout is written directly; any other single-
// sampled RGBA8 destination must be a linear transfer image, which receives
// the pixels from a scratch attachment through host memory.
static bool resolve_region_header_valid(const VkImageResolve &) { return true; }

static bool resolve_region_header_valid(const VkImageResolve2 &region)
{
    return region.sType == VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2 && !region.pNext;
}

// The scratch attachment has the destination's extent.
static constexpr uint32_t resolve_scratch_limit = OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION;

template <typename Region>
static void record_image_resolve(VkCommandBuffer buffer,
    VkImage source, VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, uint32_t count, const Region *regions)
{
    if (!command_buffer_recording(buffer)) return;
    if (!graphics_enabled(buffer->owner) || buffer->graphics_target ||
        !source || !destination || source->owner != buffer->owner ||
        destination->owner != buffer->owner || !source->live || !destination->live ||
        !source->graphics_id ||
        (!destination->graphics_id && (destination->tiling != VK_IMAGE_TILING_LINEAR ||
            !destination->storage || destination->extent.width > resolve_scratch_limit ||
            destination->extent.height > resolve_scratch_limit)) ||
        source->format != VK_FORMAT_R8G8B8A8_UNORM ||
        destination->format != VK_FORMAT_R8G8B8A8_UNORM ||
        source->samples != VK_SAMPLE_COUNT_4_BIT ||
        destination->samples != VK_SAMPLE_COUNT_1_BIT ||
        source->tiling != VK_IMAGE_TILING_OPTIMAL ||
        destination->tiling != VK_IMAGE_TILING_LINEAR ||
        !(source->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !(destination->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        (source_layout != VK_IMAGE_LAYOUT_GENERAL &&
            source_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
        (destination_layout != VK_IMAGE_LAYOUT_GENERAL &&
            destination_layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) ||
        !count || !regions || count > SIZE_MAX / sizeof(osvgpu_rgba8_resolve_region)) {
        buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &r = regions[i];
        if (!resolve_region_header_valid(r) ||
            !valid_r8_subresource(r.srcSubresource) || !valid_r8_subresource(r.dstSubresource) ||
            !valid_image_rectangle(source, r.srcOffset.x, r.srcOffset.y, r.srcOffset.z, r.extent) ||
            !valid_image_rectangle(destination, r.dstOffset.x, r.dstOffset.y, r.dstOffset.z, r.extent)) {
            buffer->bad_command = true;
            return;
        }
    }

    auto *saved = static_cast<osvgpu_rgba8_resolve_region *>(allocate_command_storage(
        buffer->pool, count * sizeof(osvgpu_rgba8_resolve_region),
        alignof(osvgpu_rgba8_resolve_region)));
    if (!saved) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    auto *command = allocate_recorded_command(buffer, osvgpu_recorded_command_type::image_resolve);
    if (!command) {
        free_command_storage(buffer->pool, saved);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &r = regions[i];
        saved[i] = {static_cast<uint32_t>(r.srcOffset.x), static_cast<uint32_t>(r.srcOffset.y),
            static_cast<uint32_t>(r.dstOffset.x), static_cast<uint32_t>(r.dstOffset.y),
            r.extent.width, r.extent.height};
    }
    command->image = source;
    command->image2 = destination;
    command->resolve_source_id = source->graphics_id;
    // A transfer image has no graphics id: its serial names it at submission.
    command->resolve_staged = !destination->graphics_id;
    command->resolve_destination_id = command->resolve_staged ?
        destination->serial : destination->graphics_id;
    if (command->resolve_staged)
        command->size = osvgpu_wddm_rgba8_attachment_layout(destination->extent.width,
            destination->extent.height).bytes;
    command->image_layout = source_layout;
    command->image_layout2 = destination_layout;
    command->region_count = count;
    command->payload = saved;
}

static VKAPI_ATTR void VKAPI_CALL cmd_resolve_image(VkCommandBuffer buffer, VkImage source,
    VkImageLayout source_layout, VkImage destination, VkImageLayout destination_layout,
    uint32_t count, const VkImageResolve *regions)
{
    record_image_resolve(buffer, source, source_layout, destination, destination_layout,
        count, regions);
}

static VKAPI_ATTR void VKAPI_CALL cmd_resolve_image2(VkCommandBuffer buffer,
    const VkResolveImageInfo2 *info)
{
    if (!command_buffer_recording(buffer)) return;
    if (!info || info->sType != VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2 || info->pNext) {
        buffer->bad_command = true;
        return;
    }
    record_image_resolve(buffer, info->srcImage, info->srcImageLayout,
        info->dstImage, info->dstImageLayout, info->regionCount, info->pRegions);
}

#ifdef OSVGPU_RECORDING_TEST_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_resolve_image(
    VkCommandBuffer buffer, VkImage source, VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, uint32_t count, const VkImageResolve *regions)
{
    record_image_resolve(buffer, source, source_layout, destination, destination_layout, count, regions);
}

extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_resolve_image2(
    VkCommandBuffer buffer, const VkResolveImageInfo2 *info)
{
    cmd_resolve_image2(buffer, info);
}

extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_resolve_image2_khr(
    VkCommandBuffer buffer, const VkResolveImageInfo2KHR *info)
{
    osvgpu_vulkan_fixture_cmd_resolve_image2(buffer, info);
}
#endif

static bool valid_image_copy_region(VkImage source, VkImage destination,
    const VkImageCopy &region)
{
    // Formats of one texel size are copy-compatible: the bytes move unchanged.
    return source && destination && transfer_texel_bytes(source) &&
        transfer_texel_bytes(source) == transfer_texel_bytes(destination) &&
        // The driver has no copy of multisampled storage.
        source->samples == VK_SAMPLE_COUNT_1_BIT &&
        destination->samples == VK_SAMPLE_COUNT_1_BIT &&
        !linear_graphics_attachment(destination) &&
        region.srcSubresource.layerCount == region.dstSubresource.layerCount &&
        valid_image_transfer_region(source, region.srcSubresource, region.srcOffset, region.extent) &&
        valid_image_transfer_region(destination, region.dstSubresource, region.dstOffset, region.extent) &&
        // An attachment source is read through its first layer only, as on main.
        (!source->graphics_id || (!region.srcSubresource.baseArrayLayer &&
            region.srcSubresource.layerCount == 1));
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_image(VkCommandBuffer command_buffer,
    VkImage source, VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, uint32_t count, const VkImageCopy *regions)
{
    if (!command_buffer_recording(command_buffer) || !source || !destination ||
        !count || !regions || source->owner != command_buffer->owner ||
        destination->owner != command_buffer->owner || !source->live ||
        !destination->live || !(source->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !(destination->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !valid_copy_image_layout(source_layout) ||
        !valid_copy_image_layout(destination_layout) ||
        count > SIZE_MAX / sizeof(VkImageCopy)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!valid_image_copy_region(source, destination, regions[i])) {
            command_buffer->bad_command = true;
            return;
        }
    }
    // The source union must be disjoint from the destination union, including
    // rectangles belonging to different regions.
    if (source == destination) {
        for (uint32_t i = 0; i < count; ++i) {
            for (uint32_t j = 0; j < count; ++j) {
                const auto &src = regions[i];
                const auto &dst = regions[j];
                if (src.srcSubresource.mipLevel != dst.dstSubresource.mipLevel ||
                    !(src.srcSubresource.aspectMask & dst.dstSubresource.aspectMask))
                    continue;
                const VkDeviceSize source_plane = VkDeviceSize{src.srcSubresource.baseArrayLayer} +
                    static_cast<uint32_t>(src.srcOffset.z);
                const VkDeviceSize destination_plane = VkDeviceSize{dst.dstSubresource.baseArrayLayer} +
                    static_cast<uint32_t>(dst.dstOffset.z);
                const uint64_t sx = static_cast<uint32_t>(src.srcOffset.x);
                const uint64_t sy = static_cast<uint32_t>(src.srcOffset.y);
                const uint64_t dx = static_cast<uint32_t>(dst.dstOffset.x);
                const uint64_t dy = static_cast<uint32_t>(dst.dstOffset.y);
                if (sx < dx + dst.extent.width && dx < sx + src.extent.width &&
                    sy < dy + dst.extent.height && dy < sy + src.extent.height &&
                    source_plane < destination_plane +
                        transfer_plane_count(dst.dstSubresource, dst.extent) &&
                    destination_plane < source_plane +
                        transfer_plane_count(src.srcSubresource, src.extent)) {
                    command_buffer->bad_command = true;
                    return;
                }
            }
        }
    }
    const size_t bytes = static_cast<size_t>(count) * sizeof(VkImageCopy);
    auto *saved = static_cast<VkImageCopy *>(allocate_command_storage(
        command_buffer->pool, bytes, alignof(VkImageCopy)));
    if (!saved) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(saved, regions, bytes);
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::image_copy);
    if (!command) {
        free_command_storage(command_buffer->pool, saved);
        return;
    }
    command->image = source;
    command->image2 = destination;
    remember_transfer_objects(command);
    command->image_layout = source_layout;
    command->image_layout2 = destination_layout;
    command->region_count = count;
    command->image_copy_regions = saved;
    if (source == destination) {
        for (uint32_t i = 0; i < count; ++i) {
            const VkDeviceSize bytes = static_cast<VkDeviceSize>(regions[i].extent.width) *
                regions[i].extent.height * transfer_texel_bytes(source);
            if (bytes > command->size) command->size = bytes;
        }
    }
}

/* WDDM fixture proc lookup only: these test-only entry points are neither
 * production dispatch nor advertised through a public version/extension. */
static bool valid_blit_endpoint(const VkImage image, const VkOffset3D &a,
    const VkOffset3D &b, const VkImageSubresourceLayers &layers)
{
    if (!image || layers.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
        layers.mipLevel >= image->mip_levels || !layers.layerCount ||
        layers.baseArrayLayer >= image->array_layers ||
        layers.layerCount > image->array_layers - layers.baseArrayLayer) return false;
    if (image->optimal_color_layout.count && image->type == VK_IMAGE_TYPE_3D) {
        const auto depth = static_cast<int32_t>(std::max(1u, image->extent.depth >> layers.mipLevel));
        if (a.z < 0 || a.z > depth || b.z < 0 || b.z > depth) return false;
    } else if (a.z != 0 || b.z != 1) {
        return false;
    }
    const auto &level = image->optimal_color_layout.levels[layers.mipLevel];
    const uint32_t width = image->optimal_color_layout.count ? level.width : image->extent.width;
    const uint32_t height = image->optimal_color_layout.count ? level.height : image->extent.height;
    const int32_t min_x = a.x < b.x ? a.x : b.x;
    const int32_t max_x = a.x > b.x ? a.x : b.x;
    const int32_t min_y = a.y < b.y ? a.y : b.y;
    const int32_t max_y = a.y > b.y ? a.y : b.y;
    return min_x >= 0 && min_y >= 0 &&
        static_cast<uint32_t>(max_x) <= width &&
        static_cast<uint32_t>(max_y) <= height;
}

static bool valid_image_blit_region(VkImage source, VkImage destination,
    const VkImageBlit &region)
{
    return source && destination &&
        (source->type == VK_IMAGE_TYPE_3D) == (destination->type == VK_IMAGE_TYPE_3D) &&
        region.srcSubresource.layerCount == region.dstSubresource.layerCount &&
        valid_blit_endpoint(source, region.srcOffsets[0], region.srcOffsets[1], region.srcSubresource) &&
        valid_blit_endpoint(destination, region.dstOffsets[0], region.dstOffsets[1], region.dstSubresource);
}

// Validates and records a blit. cmd_blit_image (vulkan/image_blit.inc) adds the
// queue requirement.
static void record_blit_image(VkCommandBuffer command_buffer,
    VkImage source, VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, uint32_t count, const VkImageBlit *regions,
    VkFilter filter)
{
    if (!command_buffer_recording(command_buffer) || !source || !destination ||
        !count || !regions ||
        (filter != VK_FILTER_NEAREST && filter != VK_FILTER_LINEAR) ||
        (filter == VK_FILTER_LINEAR &&
            (source->optimal_color_layout.count ?
                !optimal_sampled_linear_format(source->format) ||
                !(optimal_image_usage(command_buffer->owner, source->format) & VK_IMAGE_USAGE_SAMPLED_BIT) :
                !linear_texel_bytes(source->format) || !sampled_enabled(command_buffer->owner))) ||
        source->owner != command_buffer->owner || destination->owner != command_buffer->owner ||
        !source->live || !destination->live || !transfer_texel_bytes(source) ||
        !transfer_texel_bytes(destination) || linear_graphics_attachment(destination) ||
        source->samples != VK_SAMPLE_COUNT_1_BIT ||
        destination->samples != VK_SAMPLE_COUNT_1_BIT ||
        optimal_numeric_class(source->format) != optimal_numeric_class(destination->format) ||
        ((source->optimal_color_layout.count || destination->optimal_color_layout.count) &&
            (!command_buffer->owner->transfer ||
             !command_buffer->owner->transfer->backend.optimal_color_blit)) ||
        !(source->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !(destination->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !valid_copy_image_layout(source_layout) || !valid_copy_image_layout(destination_layout) ||
        count > SIZE_MAX / sizeof(VkImageBlit)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording) {

            command_buffer->bad_command = true;
        }
        return;
    }
    // Staging holds every destination region in the destination's format.
    const VkDeviceSize texel = transfer_texel_bytes(destination);
    VkDeviceSize texels = 0; // of every destination region
    for (uint32_t i = 0; i < count; ++i) {
        if (!valid_image_blit_region(source, destination, regions[i])) {

            command_buffer->bad_command = true;
            return;
        }
        const int64_t width = static_cast<int64_t>(regions[i].dstOffsets[1].x) -
            regions[i].dstOffsets[0].x;
        const int64_t height = static_cast<int64_t>(regions[i].dstOffsets[1].y) -
            regions[i].dstOffsets[0].y;
        const uint32_t depth = static_cast<uint32_t>(std::abs(
            regions[i].dstOffsets[1].z - regions[i].dstOffsets[0].z));
        const VkDeviceSize region_texels = static_cast<VkDeviceSize>(std::abs(width)) *
            std::abs(height) * depth * regions[i].dstSubresource.layerCount;
        if (region_texels > osvgpu_wddm_max_buffer_bytes / texel - texels) {
            command_buffer->bad_command = true;
            command_buffer->recording_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            return;
        }
        texels += region_texels;
    }
    if (source == destination) {
        for (uint32_t i = 0; i < count; ++i) for (uint32_t j = 0; j < count; ++j) {
            const auto &src = regions[i];
            const auto &dst = regions[j];
            if (src.srcSubresource.mipLevel != dst.dstSubresource.mipLevel)
                continue;
            const int32_t sx0 = src.srcOffsets[0].x < src.srcOffsets[1].x ? src.srcOffsets[0].x : src.srcOffsets[1].x;
            const int32_t sx1 = src.srcOffsets[0].x > src.srcOffsets[1].x ? src.srcOffsets[0].x : src.srcOffsets[1].x;
            const int32_t sy0 = src.srcOffsets[0].y < src.srcOffsets[1].y ? src.srcOffsets[0].y : src.srcOffsets[1].y;
            const int32_t sy1 = src.srcOffsets[0].y > src.srcOffsets[1].y ? src.srcOffsets[0].y : src.srcOffsets[1].y;
            const int32_t dx0 = dst.dstOffsets[0].x < dst.dstOffsets[1].x ? dst.dstOffsets[0].x : dst.dstOffsets[1].x;
            const int32_t dx1 = dst.dstOffsets[0].x > dst.dstOffsets[1].x ? dst.dstOffsets[0].x : dst.dstOffsets[1].x;
            const int32_t dy0 = dst.dstOffsets[0].y < dst.dstOffsets[1].y ? dst.dstOffsets[0].y : dst.dstOffsets[1].y;
            const int32_t dy1 = dst.dstOffsets[0].y > dst.dstOffsets[1].y ? dst.dstOffsets[0].y : dst.dstOffsets[1].y;
            if (sx0 < sx1 && sy0 < sy1 && dx0 < dx1 && dy0 < dy1 &&
                    sx0 < dx1 && dx0 < sx1 && sy0 < dy1 && dy0 < sy1) {
                command_buffer->bad_command = true;
                return;
            }
        }
    }
    const size_t bytes = static_cast<size_t>(count) * sizeof(VkImageBlit);
    auto *saved = static_cast<VkImageBlit *>(allocate_command_storage(
        command_buffer->pool, bytes, alignof(VkImageBlit)));
    if (!saved) {

        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(saved, regions, bytes);
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::image_blit);
    if (!command) {  free_command_storage(command_buffer->pool, saved); return; }
    command->image = source;
    command->image2 = destination;
    remember_transfer_objects(command);
    command->image_layout = source_layout;
    command->image_layout2 = destination_layout;
    command->region_count = count;
    command->image_blit_regions = saved;
    command->image_blit_filter = filter;
    command->size = texels * texel;
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_image2(VkCommandBuffer command_buffer,
    const VkCopyImageInfo2 *info)
{
    if (!command_buffer_recording(command_buffer)) return;
    if (!info || info->sType != VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2 ||
        !skip_create_info_chain(info->pNext) || !info->regionCount || !info->pRegions ||
        info->regionCount > SIZE_MAX / sizeof(VkImageCopy)) {
        command_buffer->bad_command = true;
        return;
    }
    const size_t bytes = static_cast<size_t>(info->regionCount) * sizeof(VkImageCopy);
    auto *regions = static_cast<VkImageCopy *>(allocate_command_storage(
        command_buffer->pool, bytes, alignof(VkImageCopy)));
    if (!regions) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &input = info->pRegions[i];
        if (input.sType != VK_STRUCTURE_TYPE_IMAGE_COPY_2 ||
            !skip_create_info_chain(input.pNext)) {
            free_command_storage(command_buffer->pool, regions);
            command_buffer->bad_command = true;
            return;
        }
        regions[i] = {input.srcSubresource, input.srcOffset, input.dstSubresource,
            input.dstOffset, input.extent};
    }
    cmd_copy_image(command_buffer, info->srcImage, info->srcImageLayout,
        info->dstImage, info->dstImageLayout, info->regionCount, regions);
    free_command_storage(command_buffer->pool, regions);
}
#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_image2(VkCommandBuffer buffer, const VkCopyImageInfo2 *info)
{
    cmd_copy_image2(buffer, info);
}

extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_image2_khr(VkCommandBuffer buffer, const VkCopyImageInfo2KHR *info)
{
    cmd_copy_image2(buffer, info);
}

#endif

// VkBlitImageInfo2 to the 1.0 regions. No structure this device supports extends
// the info or a region, so legal chains are skipped (vulkan/create_chain.inc).
template <typename Record>
static void convert_blit_image2(VkCommandBuffer command_buffer, const VkBlitImageInfo2 *info,
    Record record)
{
    if (!command_buffer_recording(command_buffer)) return;
    if (!info || info->sType != VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2 ||
        !skip_create_info_chain(info->pNext) || !info->regionCount || !info->pRegions ||
        info->regionCount > SIZE_MAX / sizeof(VkImageBlit)) {
        command_buffer->bad_command = true;
        return;
    }
    const size_t bytes = static_cast<size_t>(info->regionCount) * sizeof(VkImageBlit);
    auto *regions = static_cast<VkImageBlit *>(allocate_command_storage(
        command_buffer->pool, bytes, alignof(VkImageBlit)));
    if (!regions) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &input = info->pRegions[i];
        if (input.sType != VK_STRUCTURE_TYPE_IMAGE_BLIT_2 ||
            !skip_create_info_chain(input.pNext)) {
            free_command_storage(command_buffer->pool, regions);
            command_buffer->bad_command = true;
            return;
        }
        regions[i] = {input.srcSubresource, {input.srcOffsets[0], input.srcOffsets[1]},
            input.dstSubresource, {input.dstOffsets[0], input.dstOffsets[1]}};
    }
    record(command_buffer, info->srcImage, info->srcImageLayout,
        info->dstImage, info->dstImageLayout, info->regionCount, regions, info->filter);
    free_command_storage(command_buffer->pool, regions);
}
#ifdef OSVGPU_WDDM_FIXTURE
// The recorders without the queue requirement, for the WDDM fixture's
// transfer-only mock device.
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_blit_image(
    VkCommandBuffer b, VkImage source, VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, uint32_t count, const VkImageBlit *regions,
    VkFilter filter)
{
    record_blit_image(b, source, source_layout, destination, destination_layout, count,
        regions, filter);
}
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_blit_image2(VkCommandBuffer b, const VkBlitImageInfo2 *i) { convert_blit_image2(b, i, record_blit_image); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_blit_image2_khr(VkCommandBuffer b, const VkBlitImageInfo2KHR *i) { convert_blit_image2(b, i, record_blit_image); }
#endif

static VKAPI_ATTR void VKAPI_CALL cmd_copy_buffer_to_image2(VkCommandBuffer command_buffer,
    const VkCopyBufferToImageInfo2 *info)
{
    if (!command_buffer_recording(command_buffer)) return;
    if (!info || info->sType != VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2 ||
        !skip_create_info_chain(info->pNext) || (info->regionCount && !info->pRegions) || !info->regionCount ||
        info->regionCount > SIZE_MAX / sizeof(VkBufferImageCopy)) {
        command_buffer->bad_command = true;
        return;
    }
    const size_t bytes = static_cast<size_t>(info->regionCount) * sizeof(VkBufferImageCopy);
    auto *regions = static_cast<VkBufferImageCopy *>(allocate_command_storage(
        command_buffer->pool, bytes, alignof(VkBufferImageCopy)));
    if (!regions) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &input = info->pRegions[i];
        if (input.sType != VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2 ||
            !skip_create_info_chain(input.pNext)) {
            free_command_storage(command_buffer->pool, regions);
            command_buffer->bad_command = true;
            return;
        }
        regions[i] = {input.bufferOffset, input.bufferRowLength, input.bufferImageHeight,
            input.imageSubresource, input.imageOffset, input.imageExtent};
    }
    save_buffer_image_copy(command_buffer, osvgpu_recorded_command_type::buffer_to_image,
        info->srcBuffer, info->dstImage, info->dstImageLayout, info->regionCount, regions);
    free_command_storage(command_buffer->pool, regions);
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_image_to_buffer2(VkCommandBuffer command_buffer,
    const VkCopyImageToBufferInfo2 *info)
{
    if (!command_buffer_recording(command_buffer)) return;
    if (!info || info->sType != VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2 ||
        !skip_create_info_chain(info->pNext) || (info->regionCount && !info->pRegions) || !info->regionCount ||
        info->regionCount > SIZE_MAX / sizeof(VkBufferImageCopy)) {
        command_buffer->bad_command = true;
        return;
    }
    const size_t bytes = static_cast<size_t>(info->regionCount) * sizeof(VkBufferImageCopy);
    auto *regions = static_cast<VkBufferImageCopy *>(allocate_command_storage(
        command_buffer->pool, bytes, alignof(VkBufferImageCopy)));
    if (!regions) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    for (uint32_t i = 0; i < info->regionCount; ++i) {
        const auto &input = info->pRegions[i];
        if (input.sType != VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2 ||
            !skip_create_info_chain(input.pNext)) {
            free_command_storage(command_buffer->pool, regions);
            command_buffer->bad_command = true;
            return;
        }
        regions[i] = {input.bufferOffset, input.bufferRowLength, input.bufferImageHeight,
            input.imageSubresource, input.imageOffset, input.imageExtent};
    }
    save_buffer_image_copy(command_buffer, osvgpu_recorded_command_type::image_to_buffer,
        info->dstBuffer, info->srcImage, info->srcImageLayout, info->regionCount, regions);
    free_command_storage(command_buffer->pool, regions);
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2(VkCommandBuffer buffer,
    const VkCopyBufferToImageInfo2 *info) { cmd_copy_buffer_to_image2(buffer, info); }
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_buffer_to_image2_khr(VkCommandBuffer buffer,
    const VkCopyBufferToImageInfo2KHR *info) { cmd_copy_buffer_to_image2(buffer, info); }
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(VkCommandBuffer buffer,
    const VkCopyImageToBufferInfo2 *info) { cmd_copy_image_to_buffer2(buffer, info); }
extern "C" VKAPI_ATTR void VKAPI_CALL
osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(VkCommandBuffer buffer,
    const VkCopyImageToBufferInfo2KHR *info) { cmd_copy_image_to_buffer2(buffer, info); }
#endif

// Records a clear of a linear transfer image, which the transfer engine can
// carry out. The queue requirement is checked by cmd_clear_color_image.
static void record_clear_color_image(VkCommandBuffer command_buffer,
    VkImage image, VkImageLayout layout, const VkClearColorValue *color,
    uint32_t range_count, const VkImageSubresourceRange *ranges)
{
    if (!command_buffer_recording(command_buffer) || !image || !color || !range_count ||
        !ranges || image->owner != command_buffer->owner || !image->live ||
        !(image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !transfer_texel_bytes(image) || linear_graphics_attachment(image) || image->array_layers > 1 ||
        (image->type != VK_IMAGE_TYPE_1D && image->type != VK_IMAGE_TYPE_2D) ||
        !valid_copy_image_layout(layout) ||
        range_count > SIZE_MAX / sizeof(VkImageSubresourceRange)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < range_count; ++i) {
        const auto &range = ranges[i];
        if (range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || range.baseMipLevel != 0 ||
            (range.levelCount != 1 && range.levelCount != VK_REMAINING_MIP_LEVELS) ||
            range.baseArrayLayer != 0 ||
            (range.layerCount != 1 && range.layerCount != VK_REMAINING_ARRAY_LAYERS)) {
            command_buffer->bad_command = true;
            return;
        }
    }
    auto *saved = static_cast<VkImageSubresourceRange *>(allocate_command_storage(
        command_buffer->pool, static_cast<size_t>(range_count) * sizeof(*ranges),
        alignof(VkImageSubresourceRange)));
    if (!saved) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(saved, ranges, static_cast<size_t>(range_count) * sizeof(*ranges));
    for (uint32_t i = 0; i < range_count; ++i) {
        saved[i].levelCount = 1;
        saved[i].layerCount = 1;
    }
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::clear_image);
    if (!command) { free_command_storage(command_buffer->pool, saved); return; }
    command->image = image;
    remember_transfer_objects(command);
    command->image_layout = layout;
    command->region_count = range_count;
    command->payload = saved;
    command->size = static_cast<VkDeviceSize>(image->extent.width) * image->extent.height *
        transfer_texel_bytes(image);
    if (!command->size || image->extent.width > UINT_MAX || image->extent.height > UINT_MAX ||
        command->size > UINT_MAX) {
        command_buffer->bad_command = true;
        free_command_storage(command_buffer->pool, saved);
        auto **link = &command_buffer->commands;
        while (*link && *link != command) link = &(*link)->next;
        if (*link == command) *link = command->next;
        command->~VkRecordedCommand();
        free_command_storage(command_buffer->pool, command);
        return;
    }
    // One texel of the image's format, as the bytes lie in memory. R8 takes the
    // first component; BGRA8 stores blue first.
    encode_optimal_clear(image->format, *color, command->clear_texel);
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_clear_color_image(
    VkCommandBuffer cb, VkImage image, VkImageLayout layout, const VkClearColorValue *color,
    uint32_t count, const VkImageSubresourceRange *ranges)
{ record_clear_color_image(cb, image, layout, color, count, ranges); }
#endif // OSVGPU_WDDM_FIXTURE


static VKAPI_ATTR void VKAPI_CALL cmd_update_buffer(VkCommandBuffer command_buffer,
    VkBuffer destination, VkDeviceSize destination_offset, VkDeviceSize data_size,
    const void *data)
{
    if (!command_buffer_recording(command_buffer) || !destination || !data ||
        destination->owner != command_buffer->owner || !destination->live ||
        destination->destroy_requested ||
        !(destination->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        destination_offset >= destination->size || !data_size || data_size > 65536 ||
        (destination_offset & 3u) || (data_size & 3u) ||
        data_size > destination->size - destination_offset) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    auto *payload = static_cast<void *>(allocate_command_storage(command_buffer->pool,
        static_cast<size_t>(data_size), alignof(uint32_t)));
    if (!payload) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(payload, data, static_cast<size_t>(data_size));
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::update);
    if (!command) {
        free_command_storage(command_buffer->pool, payload);
        return;
    }
    command->destination = destination;
    remember_transfer_objects(command);
    command->offset = destination_offset;
    command->size = data_size;
    command->payload = payload;
}

static VKAPI_ATTR void VKAPI_CALL cmd_fill_buffer(VkCommandBuffer command_buffer,
    VkBuffer destination, VkDeviceSize destination_offset, VkDeviceSize size,
    uint32_t data)
{
    if (!command_buffer_recording(command_buffer) || !destination ||
        destination->owner != command_buffer->owner || !destination->live ||
        destination->destroy_requested ||
        !(destination->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        !command_buffer->owner->maintenance1_enabled ||
        destination_offset >= destination->size || (destination_offset & 3u) ||
        (size != VK_WHOLE_SIZE && (!size || (size & 3u))) ||
        (size != VK_WHOLE_SIZE && size > destination->size - destination_offset)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    const VkDeviceSize remaining = destination->size - destination_offset;
    const VkDeviceSize resolved_size = size == VK_WHOLE_SIZE ? remaining & ~VkDeviceSize(3) : size;
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::fill);
    if (!command) return;
    command->destination = destination;
    remember_transfer_objects(command);
    command->offset = destination_offset;
    command->size = resolved_size;
    command->fill_value = data;
}

static bool valid_transfer_barrier_stage_mask(VkPipelineStageFlags stages)
{
    constexpr VkPipelineStageFlags supported = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT |
        VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    return stages && !(stages & ~supported);
}

static bool valid_transfer_barrier_access(VkAccessFlags access,
    VkPipelineStageFlags stages)
{
    constexpr VkAccessFlags supported = VK_ACCESS_TRANSFER_READ_BIT |
        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT |
        VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT |
        VK_ACCESS_MEMORY_WRITE_BIT;
    if (access & ~supported) return false;
    constexpr VkAccessFlags transfer = VK_ACCESS_TRANSFER_READ_BIT |
        VK_ACCESS_TRANSFER_WRITE_BIT;
    constexpr VkAccessFlags host = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT;
    if ((access & transfer) && !(stages & (VK_PIPELINE_STAGE_TRANSFER_BIT |
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT))) return false;
    if ((access & host) && !(stages & VK_PIPELINE_STAGE_HOST_BIT)) return false;
    return true;
}

static bool valid_barrier_image_range(VkImage image, const VkImageSubresourceRange &range)
{
    const bool packed = image->format == VK_FORMAT_D24_UNORM_S8_UINT;
    const VkImageAspectFlags aspect = packed ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT :
        image->format == VK_FORMAT_D16_UNORM ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    return range.aspectMask == aspect && !range.baseArrayLayer &&
        range.baseMipLevel < image->mip_levels && range.levelCount &&
        (range.levelCount <= image->mip_levels - range.baseMipLevel ||
            ((image->mip_levels > 1 || aspect != VK_IMAGE_ASPECT_COLOR_BIT) &&
                range.levelCount == VK_REMAINING_MIP_LEVELS)) &&
        // A layered attachment takes its first layer (main's rule) or all of
        // them; other images transition all their layers at once.
        (image->graphics_id ?
            range.layerCount == 1 || range.layerCount == image->array_layers ||
                ((aspect != VK_IMAGE_ASPECT_COLOR_BIT || image->array_layers > 1) &&
                    range.layerCount == VK_REMAINING_ARRAY_LAYERS) :
            range.layerCount == image->array_layers ||
                ((aspect == VK_IMAGE_ASPECT_DEPTH_BIT || image->array_layers > 1) &&
                    range.layerCount == VK_REMAINING_ARRAY_LAYERS));
}

static VkImageLayout canonical_layout(VkImage image, VkImageLayout layout)
{
    return canonical_layout(image->owner, image->format != VK_FORMAT_D16_UNORM, layout);
}

static bool valid_image_layout(VkImage image, VkImageLayout layout, bool new_layout)
{
#ifdef OSVGPU_GDI_PRESENT
    if (image->swapchain_owned && (layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ||
            layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
        return true;
#endif
    if (image->format == VK_FORMAT_D16_UNORM || image->format == VK_FORMAT_D24_UNORM_S8_UINT) {
        if (d16_render_layout(image->owner, layout) ||
            layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
            return (image->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
        if (layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
            return (image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
        if (layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
            return (image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
        return layout == VK_IMAGE_LAYOUT_GENERAL ||
            (!new_layout && layout == VK_IMAGE_LAYOUT_UNDEFINED);
    }
    if (layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
        return image->owner->transfer && image->owner->transfer->backend.spirv_depth_draw &&
            (image->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    if (layout == VK_IMAGE_LAYOUT_GENERAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
        return true;
    if (layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        return sampled_enabled(image->owner) && (image->usage & VK_IMAGE_USAGE_SAMPLED_BIT);
    return !new_layout && (layout == VK_IMAGE_LAYOUT_UNDEFINED ||
        layout == VK_IMAGE_LAYOUT_PREINITIALIZED);
}

static bool image_barrier_family(VkImage image, uint32_t src, uint32_t dst,
    VkImageLayout old_layout, VkImageLayout new_layout)
{
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (image && image->win32_shared &&
        ((src == VK_QUEUE_FAMILY_EXTERNAL && dst == 0 && old_layout == VK_IMAGE_LAYOUT_GENERAL) ||
         (src == 0 && dst == VK_QUEUE_FAMILY_EXTERNAL && new_layout == VK_IMAGE_LAYOUT_GENERAL)))
        return true;
#else
    (void)image;
    (void)old_layout;
    (void)new_layout;
#endif
    return (src == VK_QUEUE_FAMILY_IGNORED && dst == VK_QUEUE_FAMILY_IGNORED) ||
        (src == 0 && dst == 0);
}

static VKAPI_ATTR void VKAPI_CALL cmd_pipeline_barrier(VkCommandBuffer command_buffer,
    VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage,
    VkDependencyFlags dependency_flags, uint32_t memory_barrier_count,
    const VkMemoryBarrier *memory_barriers, uint32_t buffer_barrier_count,
    const VkBufferMemoryBarrier *buffer_barriers, uint32_t image_barrier_count,
    const VkImageMemoryBarrier *image_barriers)
{
    const bool recording = command_buffer_recording(command_buffer);
    const bool compute = recording && compute_enabled(command_buffer->owner);
    const bool graphics = recording && graphics_enabled(command_buffer->owner);
    // Depth draws and sampled draws both wait on shader stages.
    const bool depth = graphics && (command_buffer->owner->transfer->backend.spirv_depth_draw ||
        sampled_enabled(command_buffer->owner));
    const bool graphics_barrier = depth
#ifdef OSVGPU_GDI_PRESENT
        || (graphics && command_buffer->owner->swapchain_enabled)
#endif
        ;
    const VkDevice owner = recording ? command_buffer->owner : VK_NULL_HANDLE;
    const auto valid_stages = [compute, graphics, graphics_barrier, owner](VkPipelineStageFlags stages) {
        // VK_PIPELINE_STAGE_NONE.
        if (!stages && owner && owner->synchronization2_feature) return true;
        const VkPipelineStageFlags rest = stages & ~osvgpu_draw_sync_stages(owner);
        if (stages && !rest) return true;
        return (compute || graphics_barrier) ?
            (wait_scope_valid(rest & ~VK_PIPELINE_STAGE_HOST_BIT, compute, graphics) ||
             rest == VK_PIPELINE_STAGE_HOST_BIT) : valid_transfer_barrier_stage_mask(rest);
    };
    const auto valid_access = [compute, graphics, graphics_barrier, owner](VkAccessFlags access, VkPipelineStageFlags stages) {
        if (!osvgpu_take_draw_access(owner, access, stages)) return false;
        return (compute || graphics_barrier) ? compute_barrier_access_valid(access, stages, graphics) :
            valid_transfer_barrier_access(access, stages);
    };
    bool valid = recording && valid_stages(src_stage) && valid_stages(dst_stage) &&
        !(dependency_flags & ~(VK_DEPENDENCY_BY_REGION_BIT |
            (owner->device_group_enabled ? VK_DEPENDENCY_DEVICE_GROUP_BIT : 0))) &&
        (!memory_barrier_count || memory_barriers) &&
        (!buffer_barrier_count || buffer_barriers) &&
        (!image_barrier_count || image_barriers) &&
        memory_barrier_count <= SIZE_MAX / sizeof(VkMemoryBarrier) &&
        buffer_barrier_count <= SIZE_MAX / sizeof(VkBufferMemoryBarrier) &&
        image_barrier_count <= SIZE_MAX / sizeof(VkImageMemoryBarrier);
    for (uint32_t i = 0; valid && i < memory_barrier_count; ++i) {
        const auto &barrier = memory_barriers[i];
        valid = barrier.sType == VK_STRUCTURE_TYPE_MEMORY_BARRIER && !barrier.pNext &&
            valid_access(barrier.srcAccessMask, src_stage) &&
            valid_access(barrier.dstAccessMask, dst_stage);
    }
    for (uint32_t i = 0; valid && i < buffer_barrier_count; ++i) {
        const auto &barrier = buffer_barriers[i];
        const bool same_ignored = barrier.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
            barrier.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED;
        const bool same_family = barrier.srcQueueFamilyIndex == 0 &&
            barrier.dstQueueFamilyIndex == 0;
        VkBuffer buffer = barrier.buffer;
        const VkDeviceSize size = barrier.size == VK_WHOLE_SIZE && buffer &&
            barrier.offset < buffer->size ? buffer->size - barrier.offset : barrier.size;
        valid = barrier.sType == VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER &&
            !barrier.pNext && (same_ignored || same_family) && buffer &&
            buffer->owner == command_buffer->owner && buffer->live &&
            !buffer->destroy_requested && barrier.offset < buffer->size && size &&
            size <= buffer->size - barrier.offset &&
            valid_access(barrier.srcAccessMask, src_stage) &&
            valid_access(barrier.dstAccessMask, dst_stage);
    }
    for (uint32_t i = 0; valid && i < image_barrier_count; ++i) {
        const auto &barrier = image_barriers[i];
        VkImage image = barrier.image;
        const VkImageSubresourceRange &range = barrier.subresourceRange;
        valid = barrier.sType == VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER &&
            !barrier.pNext && image &&
            image_barrier_family(image, barrier.srcQueueFamilyIndex, barrier.dstQueueFamilyIndex,
                barrier.oldLayout, barrier.newLayout) &&
            image->owner == command_buffer->owner && image->live && !image->destroy_requested &&
            valid_barrier_image_range(image, range) &&
            valid_image_layout(image, canonical_layout(image, barrier.oldLayout), false) &&
            valid_image_layout(image, canonical_layout(image, barrier.newLayout), true) &&
            valid_access(barrier.srcAccessMask, src_stage) &&
            valid_access(barrier.dstAccessMask, dst_stage);
    }
    if (!valid) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    if (command_buffer->barrier_check_only) return;
    auto *command = allocate_recorded_command(command_buffer,
        osvgpu_recorded_command_type::barrier);
    if (!command) return;
    command->src_stage = src_stage;
    command->dst_stage = dst_stage;
    command->dependency_flags = dependency_flags;
    command->memory_barrier_count = memory_barrier_count;
    command->buffer_barrier_count = buffer_barrier_count;
    command->image_barrier_count = image_barrier_count;
    if (memory_barrier_count) {
        command->memory_barriers = static_cast<VkMemoryBarrier *>(allocate_command_storage(
            command_buffer->pool, static_cast<size_t>(memory_barrier_count) *
                sizeof(VkMemoryBarrier), alignof(VkMemoryBarrier)));
        if (!command->memory_barriers) {
            command_buffer->bad_command = true;
            command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        std::memcpy(command->memory_barriers, memory_barriers,
            static_cast<size_t>(memory_barrier_count) * sizeof(VkMemoryBarrier));
    }
    if (buffer_barrier_count) {
        command->buffer_barriers = static_cast<VkBufferMemoryBarrier *>(allocate_command_storage(
            command_buffer->pool, static_cast<size_t>(buffer_barrier_count) *
                sizeof(VkBufferMemoryBarrier), alignof(VkBufferMemoryBarrier)));
        if (!command->buffer_barriers) {
            command_buffer->bad_command = true;
            command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        std::memcpy(command->buffer_barriers, buffer_barriers,
            static_cast<size_t>(buffer_barrier_count) * sizeof(VkBufferMemoryBarrier));
    }
    if (image_barrier_count) {
        command->image_barriers = static_cast<VkImageMemoryBarrier *>(allocate_command_storage(
            command_buffer->pool, static_cast<size_t>(image_barrier_count) *
                sizeof(VkImageMemoryBarrier), alignof(VkImageMemoryBarrier)));
        if (!command->image_barriers) {
            command_buffer->bad_command = true;
            command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        std::memcpy(command->image_barriers, image_barriers,
            static_cast<size_t>(image_barrier_count) * sizeof(VkImageMemoryBarrier));
        for (uint32_t i = 0; i < image_barrier_count; ++i) {
            VkImageMemoryBarrier &kept = command->image_barriers[i];
            kept.oldLayout = canonical_layout(kept.image, kept.oldLayout);
            kept.newLayout = canonical_layout(kept.image, kept.newLayout);
        }
    }
}

// Synchronization2 records one legacy
// recorder node per barrier so unrelated barrier scopes never get ORed.
// The WDDM callback model has no native pipeline barrier packet; the recorder
// preserves order, resources and image layout plans for the supported subset.
// A node orders nothing by itself: the queue waits for each GPU packet before it
// goes on to the next command (osvgpu_submit_wddm_packet_mask), which is at
// least as strong as any dependency within a submission. A queue that stops
// doing that must give these nodes a real wait and cache maintenance.
//
// Synchronization2 scopes are checked in two steps. First, each access is
// paired with the stages that perform it (vk.xml <sync>), on the 64-bit masks,
// before any stage is folded into a coarser legacy one. Then the legacy masks
// made here go through cmd_pipeline_barrier, which stays the one place that
// decides which stages and accesses the device's profile has.
static bool barrier2_stage(VkPipelineStageFlags2 stage, VkPipelineStageFlags &legacy)
{
    // These bits have the same value and meaning as legacy stage flags.
    constexpr VkPipelineStageFlags2 same = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT |
        VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
        VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT |
        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_2_HOST_BIT |
        VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT |
        VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
    constexpr VkPipelineStageFlags2 transfer_parts = VK_PIPELINE_STAGE_2_COPY_BIT |
        VK_PIPELINE_STAGE_2_RESOLVE_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT |
        VK_PIPELINE_STAGE_2_CLEAR_BIT;
    constexpr VkPipelineStageFlags2 vertex_input_parts =
        VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT |
        VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
    // Tessellation and geometry shaders are disabled features, so of the
    // pre-rasterization stages only the vertex shader remains.
    constexpr VkPipelineStageFlags2 pre_rasterization =
        VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT;
    if (stage & ~(same | transfer_parts | vertex_input_parts | pre_rasterization))
        return false;
    legacy = static_cast<VkPipelineStageFlags>(stage & same);
    if (stage & transfer_parts) legacy |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (stage & vertex_input_parts) legacy |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    if (stage & pre_rasterization) legacy |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    return true;
}

static bool barrier2_access(VkAccessFlags2 access, VkAccessFlags &legacy,
    VkPipelineStageFlags2 stage)
{
    constexpr VkPipelineStageFlags2 commands = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    constexpr VkPipelineStageFlags2 graphics =
        commands | VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
    constexpr VkPipelineStageFlags2 shader = graphics |
        VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
        VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT;
    constexpr VkPipelineStageFlags2 depth = graphics |
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkPipelineStageFlags2 color = graphics |
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr VkPipelineStageFlags2 transfer = commands |
        VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT |
        VK_PIPELINE_STAGE_2_RESOLVE_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT;
    // ALL_COMMANDS does not include the host.
    constexpr VkPipelineStageFlags2 host = VK_PIPELINE_STAGE_2_HOST_BIT;
    // The registry also lets the fragment shader read color and depth
    // attachments. The legacy validators do not, so this does not either.
    struct rule {
        VkAccessFlags2 access;
        VkPipelineStageFlags2 stages; // zero: any stage mask, even NONE
        VkAccessFlags legacy;
    };
    static constexpr rule rules[] = {
        {VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
            graphics | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
            VK_ACCESS_INDIRECT_COMMAND_READ_BIT},
        {VK_ACCESS_2_INDEX_READ_BIT, graphics | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
            VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_INDEX_READ_BIT},
        {VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT,
            graphics | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
                VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,
            VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT},
        {VK_ACCESS_2_UNIFORM_READ_BIT, shader, VK_ACCESS_UNIFORM_READ_BIT},
        {VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT,
            graphics | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            VK_ACCESS_INPUT_ATTACHMENT_READ_BIT},
        {VK_ACCESS_2_SHADER_READ_BIT, shader, VK_ACCESS_SHADER_READ_BIT},
        {VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, shader, VK_ACCESS_SHADER_READ_BIT},
        {VK_ACCESS_2_SHADER_STORAGE_READ_BIT, shader, VK_ACCESS_SHADER_READ_BIT},
        {VK_ACCESS_2_SHADER_WRITE_BIT, shader, VK_ACCESS_SHADER_WRITE_BIT},
        {VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, shader, VK_ACCESS_SHADER_WRITE_BIT},
        {VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT, color,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT},
        {VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, color,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT},
        {VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT, depth,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT},
        {VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, depth,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT},
        {VK_ACCESS_2_TRANSFER_READ_BIT, transfer, VK_ACCESS_TRANSFER_READ_BIT},
        {VK_ACCESS_2_TRANSFER_WRITE_BIT, transfer | VK_PIPELINE_STAGE_2_CLEAR_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT},
        {VK_ACCESS_2_HOST_READ_BIT, host, VK_ACCESS_HOST_READ_BIT},
        {VK_ACCESS_2_HOST_WRITE_BIT, host, VK_ACCESS_HOST_WRITE_BIT},
        // Generic memory bits are valid even when the effective scope is empty.
        {VK_ACCESS_2_MEMORY_READ_BIT, 0, VK_ACCESS_MEMORY_READ_BIT},
        {VK_ACCESS_2_MEMORY_WRITE_BIT, 0, VK_ACCESS_MEMORY_WRITE_BIT},
        {VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT,
            graphics | VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT,
            VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT},
    };
    legacy = 0;
    for (const rule &item : rules) {
        if (!(access & item.access)) continue;
        if (item.stages && !(stage & item.stages)) return false;
        legacy |= item.legacy;
        access &= ~item.access;
    }
    return !access; // nothing without a rule
}

// recording_error is left alone: cmd_pipeline_barrier sets it when an
// allocation fails. A scope the device does not have is not an allocation
// failure.
static void rollback_barrier2_recording(VkCommandBuffer cb, VkRecordedCommand *old_tail)
{
    VkRecordedCommand *first = old_tail ? old_tail->next : cb->commands;
    if (old_tail) old_tail->next = nullptr; else cb->commands = nullptr;
    while (first) {
        VkRecordedCommand *next = first->next;
        free_command_storage(cb->pool, first->memory_barriers);
        free_command_storage(cb->pool, first->buffer_barriers);
        free_command_storage(cb->pool, first->image_barriers);
        release_recorded_dependencies2(cb->pool, *first);
        free_command_storage(cb->pool, first->wait_events);
        first->~VkRecordedCommand();
        free_command_storage(cb->pool, first);
        first = next;
    }
    cb->bad_command = true;
}

// The checks on a dependency that do not depend on the device's profile, for
// every barrier and before anything is appended. The caller has checked that
// the command buffer is recording.
static bool barrier2_dependency_well_formed(VkCommandBuffer cb,
    const VkDependencyInfo *info, VkDependencyFlags allowed_flags)
{
    if (!info ||
        info->sType != VK_STRUCTURE_TYPE_DEPENDENCY_INFO || info->pNext ||
        (info->dependencyFlags & ~allowed_flags) ||
        (info->memoryBarrierCount && !info->pMemoryBarriers) ||
        (info->bufferMemoryBarrierCount && !info->pBufferMemoryBarriers) ||
        (info->imageMemoryBarrierCount && !info->pImageMemoryBarriers) ||
        info->memoryBarrierCount > SIZE_MAX / sizeof(VkMemoryBarrier2) ||
        info->bufferMemoryBarrierCount > SIZE_MAX / sizeof(VkBufferMemoryBarrier2) ||
        info->imageMemoryBarrierCount > SIZE_MAX / sizeof(VkImageMemoryBarrier2) ||
        info->memoryBarrierCount > UINT32_MAX - info->bufferMemoryBarrierCount ||
        info->memoryBarrierCount + info->bufferMemoryBarrierCount >
            UINT32_MAX - info->imageMemoryBarrierCount) return false;
    auto validate_stages = [](VkPipelineStageFlags2 src, VkPipelineStageFlags2 dst) {
        VkPipelineStageFlags a{}, b{};
        return barrier2_stage(src, a) && barrier2_stage(dst, b);
    };
    // Validate the complete dependency before appending any command.
    for (uint32_t i = 0; i < info->memoryBarrierCount; ++i) {
        const auto &b = info->pMemoryBarriers[i];
        VkAccessFlags a{}, z{};
        if (b.sType != VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 || b.pNext ||
            !validate_stages(b.srcStageMask, b.dstStageMask) ||
            !barrier2_access(b.srcAccessMask, a, b.srcStageMask) ||
            !barrier2_access(b.dstAccessMask, z, b.dstStageMask)) return false;
    }
    for (uint32_t i = 0; i < info->bufferMemoryBarrierCount; ++i) {
        const auto &b = info->pBufferMemoryBarriers[i]; VkAccessFlags a{}, z{};
        VkBuffer buffer = b.buffer;
        bool family = (b.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
            b.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED) ||
            (b.srcQueueFamilyIndex == 0 && b.dstQueueFamilyIndex == 0);
        VkDeviceSize size = b.size == VK_WHOLE_SIZE && buffer && b.offset < buffer->size ?
            buffer->size - b.offset : b.size;
        if (b.sType != VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2 || b.pNext || !family ||
            !buffer || buffer->owner != cb->owner || !buffer->live || buffer->destroy_requested ||
            b.offset >= buffer->size || !size || size > buffer->size - b.offset ||
            !validate_stages(b.srcStageMask, b.dstStageMask) ||
            !barrier2_access(b.srcAccessMask, a, b.srcStageMask) ||
            !barrier2_access(b.dstAccessMask, z, b.dstStageMask)) return false;
    }
    for (uint32_t i = 0; i < info->imageMemoryBarrierCount; ++i) {
        const auto &b = info->pImageMemoryBarriers[i]; VkAccessFlags a{}, z{};
        VkImage image = b.image; const auto &r = b.subresourceRange;
        const bool family = image_barrier_family(image, b.srcQueueFamilyIndex,
            b.dstQueueFamilyIndex, b.oldLayout, b.newLayout);
        if (b.sType != VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 || b.pNext || !family ||
            !image || image->owner != cb->owner || !image->live || image->destroy_requested ||
            (b.oldLayout != b.newLayout &&
                ((b.newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) ||
                 (b.newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && !(image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)))) ||
            !valid_barrier_image_range(image, r) ||
            // Equal layouts mean no transition, and both values are ignored.
            (b.oldLayout != b.newLayout &&
                (!valid_image_layout(image, canonical_layout(image, b.oldLayout), false) ||
                 !valid_image_layout(image, canonical_layout(image, b.newLayout), true))) ||
            !validate_stages(b.srcStageMask, b.dstStageMask) ||
            !barrier2_access(b.srcAccessMask, a, b.srcStageMask) ||
            !barrier2_access(b.dstAccessMask, z, b.dstStageMask)) return false;
    }
    return true;
}

// Hands each barrier of a well formed dependency to cmd_pipeline_barrier, which
// knows the device's profile, in "nodes" calls. Each records one node, or with
// check_only nothing. On false the command buffer is bad, and the caller rolls
// back what was recorded.
static bool lower_barrier2_dependency(VkCommandBuffer cb, const VkDependencyInfo *info,
    uint32_t nodes, bool check_only)
{
    VkRecordedCommand *tail = cb->commands; while (tail && tail->next) tail = tail->next;
    const uint32_t total = info->memoryBarrierCount + info->bufferMemoryBarrierCount +
        info->imageMemoryBarrierCount;
    for (uint32_t n = 0; n < nodes; ++n) {
        VkMemoryBarrier mb{}; VkBufferMemoryBarrier bb{}; VkImageMemoryBarrier ib{};
        VkPipelineStageFlags src = VK_PIPELINE_STAGE_TRANSFER_BIT, dst = VK_PIPELINE_STAGE_TRANSFER_BIT;
        uint32_t mc = 0, bc = 0, ic = 0;
        if (n < info->memoryBarrierCount) {
            const auto &s = info->pMemoryBarriers[n]; VkAccessFlags a{}, z{};
            barrier2_stage(s.srcStageMask, src); barrier2_stage(s.dstStageMask, dst);
            barrier2_access(s.srcAccessMask, a, s.srcStageMask); barrier2_access(s.dstAccessMask, z, s.dstStageMask);
            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER; mb.srcAccessMask = a; mb.dstAccessMask = z; mc = 1;
        } else if (n < info->memoryBarrierCount + info->bufferMemoryBarrierCount) {
            const auto &s = info->pBufferMemoryBarriers[n - info->memoryBarrierCount]; VkAccessFlags a{}, z{};
            barrier2_stage(s.srcStageMask, src); barrier2_stage(s.dstStageMask, dst);
            barrier2_access(s.srcAccessMask, a, s.srcStageMask); barrier2_access(s.dstAccessMask, z, s.dstStageMask);
            bb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER; bb.srcAccessMask = a; bb.dstAccessMask = z;
            bb.srcQueueFamilyIndex = s.srcQueueFamilyIndex; bb.dstQueueFamilyIndex = s.dstQueueFamilyIndex;
            bb.buffer = s.buffer; bb.offset = s.offset; bb.size = s.size; bc = 1;
        } else if (total) {
            const auto &s = info->pImageMemoryBarriers[n - info->memoryBarrierCount - info->bufferMemoryBarrierCount]; VkAccessFlags a{}, z{};
            barrier2_stage(s.srcStageMask, src); barrier2_stage(s.dstStageMask, dst);
            barrier2_access(s.srcAccessMask, a, s.srcStageMask); barrier2_access(s.dstAccessMask, z, s.dstStageMask);
            ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER; ib.srcAccessMask = a; ib.dstAccessMask = z;
            ib.oldLayout = s.oldLayout; ib.newLayout = s.newLayout;
            if (s.oldLayout == s.newLayout) ib.oldLayout = ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib.srcQueueFamilyIndex = s.srcQueueFamilyIndex;
            ib.dstQueueFamilyIndex = s.dstQueueFamilyIndex; ib.image = s.image; ib.subresourceRange = s.subresourceRange; ic = 1;
        }
        cb->barrier_check_only = check_only;
        cmd_pipeline_barrier(cb, src ? src : static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_TRANSFER_BIT),
            dst ? dst : static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_TRANSFER_BIT), info->dependencyFlags,
            mc, mc ? &mb : nullptr, bc, bc ? &bb : nullptr, ic, ic ? &ib : nullptr);
        cb->barrier_check_only = false;
        if (check_only) {
            if (cb->bad_command) return false;
            continue;
        }
        VkRecordedCommand *created = tail ? tail->next : cb->commands;
        if (created) {
            created->src_stage = src; created->dst_stage = dst;
            if (n < info->memoryBarrierCount) {
                created->src_stage2 = info->pMemoryBarriers[n].srcStageMask;
                created->dst_stage2 = info->pMemoryBarriers[n].dstStageMask;
                created->src_access2 = info->pMemoryBarriers[n].srcAccessMask;
                created->dst_access2 = info->pMemoryBarriers[n].dstAccessMask;
            } else if (n < info->memoryBarrierCount + info->bufferMemoryBarrierCount) {
                const auto &scope = info->pBufferMemoryBarriers[n - info->memoryBarrierCount];
                created->src_stage2 = scope.srcStageMask; created->dst_stage2 = scope.dstStageMask;
                created->src_access2 = scope.srcAccessMask; created->dst_access2 = scope.dstAccessMask;
            } else if (total) {
                const auto &scope = info->pImageMemoryBarriers[n - info->memoryBarrierCount - info->bufferMemoryBarrierCount];
                created->src_stage2 = scope.srcStageMask; created->dst_stage2 = scope.dstStageMask;
                created->src_access2 = scope.srcAccessMask; created->dst_access2 = scope.dstAccessMask;
                created->barrier2_no_layout_transition = scope.oldLayout == scope.newLayout;
            }
        }
        if (cb->bad_command) return false;
        tail = created;
    }
    return true;
}

static void cmd_pipeline_barrier2(VkCommandBuffer cb, const VkDependencyInfo *info)
{
    // Ask once for the whole dependency, before anything is appended.
    if (command_buffer_recording(cb) && !cb->bad_command &&
        !admit_command(cb, osvgpu_command_class::synchronization)) return;
    if (!command_buffer_recording(cb) || cb->bad_command ||
        !barrier2_dependency_well_formed(cb, info, VK_DEPENDENCY_BY_REGION_BIT)) {
        if (cb && cb->state == osvgpu_command_state::recording) cb->bad_command = true;
        return;
    }
    VkRecordedCommand *tail = cb->commands; while (tail && tail->next) tail = tail->next;
    const uint32_t total = info->memoryBarrierCount + info->bufferMemoryBarrierCount +
        info->imageMemoryBarrierCount;
    // A dependency with no barrier still records one node.
    if (!lower_barrier2_dependency(cb, info, total ? total : 1, false))
        rollback_barrier2_recording(cb, tail);
}
#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2(
    VkCommandBuffer cb, const VkDependencyInfo *info) { cmd_pipeline_barrier2(cb, info); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(
    VkCommandBuffer cb, const VkDependencyInfoKHR *info) { cmd_pipeline_barrier2(cb, info); }
extern "C" uint32_t osvgpu_vulkan_fixture_barrier2_record_count(VkCommandBuffer cb)
{
    uint32_t count = 0;
    for (auto *command = cb ? cb->commands : nullptr; command; command = command->next)
        if (command->type == osvgpu_recorded_command_type::barrier) ++count;
    return count;
}
extern "C" bool osvgpu_vulkan_fixture_barrier2_scope_matches(VkCommandBuffer cb,
    uint32_t index, VkPipelineStageFlags2 src, VkPipelineStageFlags2 dst,
    VkAccessFlags2 src_access, VkAccessFlags2 dst_access, VkStructureType type)
{
    for (auto *command = cb ? cb->commands : nullptr; command; command = command->next) {
        if (command->type != osvgpu_recorded_command_type::barrier) continue;
        if (index--) continue;
        if (command->src_stage2 != src || command->dst_stage2 != dst ||
            command->src_access2 != src_access || command->dst_access2 != dst_access)
            return false;
        switch (type) {
        case VK_STRUCTURE_TYPE_MEMORY_BARRIER_2:
            return command->memory_barrier_count == 1;
        case VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2:
            return command->buffer_barrier_count == 1;
        case VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2:
            return command->image_barrier_count == 1;
        default:
            return false;
        }
    }
    return false;
}
#endif

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_wait_events(VkCommandBuffer command_buffer,
    uint32_t event_count, const VkEvent *events, VkPipelineStageFlags src_stage,
    VkPipelineStageFlags dst_stage, uint32_t memory_barrier_count,
    const VkMemoryBarrier *memory_barriers, uint32_t buffer_barrier_count,
    const VkBufferMemoryBarrier *buffer_barriers, uint32_t image_barrier_count,
    const VkImageMemoryBarrier *image_barriers)
{
    if (!command_buffer_recording(command_buffer) || !event_count || !events ||
        event_count > SIZE_MAX / sizeof(VkEvent) ||
        src_stage != VK_PIPELINE_STAGE_TRANSFER_BIT ||
        dst_stage != VK_PIPELINE_STAGE_TRANSFER_BIT) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    VkDevice device = command_buffer->owner;
    AcquireSRWLockShared(&device->sync_lock);
    bool owned = true;
    for (uint32_t i = 0; i < event_count; ++i)
        if (!events[i] || find_event(device, events[i]) != events[i]) {
            owned = false;
            break;
        }
    ReleaseSRWLockShared(&device->sync_lock);
    if (!owned) {
        command_buffer->bad_command = true;
        return;
    }

    VkRecordedCommand *previous_tail = command_buffer->commands;
    while (previous_tail && previous_tail->next) previous_tail = previous_tail->next;
    cmd_pipeline_barrier(command_buffer, src_stage, dst_stage, 0,
        memory_barrier_count, memory_barriers, buffer_barrier_count,
        buffer_barriers, image_barrier_count, image_barriers);
    if (command_buffer->bad_command) return;
    VkRecordedCommand *command = previous_tail ? previous_tail->next :
        command_buffer->commands;
    if (!command || command->type != osvgpu_recorded_command_type::barrier) {
        command_buffer->bad_command = true;
        return;
    }
    command->type = osvgpu_recorded_command_type::wait_events;
    command->wait_events = static_cast<VkEvent *>(allocate_command_storage(
        command_buffer->pool, static_cast<size_t>(event_count) * sizeof(VkEvent),
        alignof(VkEvent)));
    if (!command->wait_events) {
        command_buffer->bad_command = true;
        command_buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(command->wait_events, events,
        static_cast<size_t>(event_count) * sizeof(VkEvent));
    command->wait_event_count = event_count;
}
#endif

// Call with sync_lock held. Compare identities without dereferencing
// handles that may have been removed or reused since recording.
static bool descriptor_dependencies_live(VkDevice device, const VkRecordedCommand &command)
{
    const auto layout = find_pipeline_layout(device, command.pipeline_layout);
    if (!layout || layout->generation != command.descriptor_layout_generation)
        return false;
    for (uint32_t i = 0; i < command.descriptor_set_count; ++i) {
        const auto set = find_device_descriptor_set(device, command.descriptor_sets[i]);
        if (!set || set->generation != command.descriptor_set_generations[i])
            return false;
    }
    return true;
}

static bool push_descriptor_dependencies_live(VkDevice device,
    const VkRecordedCommand &command)
{
    const auto layout = find_pipeline_layout(device, command.pipeline_layout);
    return layout && layout->generation == command.descriptor_layout_generation &&
        command.descriptor_set < layout->set_layout_count &&
        (layout->set_layouts[command.descriptor_set].flags &
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
}

// Call with sync_lock held. Secondary streams are retained by execute records;
// walk them here so a primary cannot become executable with stale dependencies.
static bool command_buffer_descriptor_dependencies_live(VkDevice device,
    VkCommandBuffer buffer)
{
    if (!buffer || !buffer->live || buffer->owner != device) return false;
    if (!descriptor_buffer_recording_dependencies_live(device, buffer)) return false;
    for (auto *command = buffer->commands; command; command = command->next) {
        if (command->type == osvgpu_recorded_command_type::bind_descriptor_sets &&
            !descriptor_dependencies_live(device, *command)) return false;
        if (command->type == osvgpu_recorded_command_type::push_descriptor_set &&
            !push_descriptor_dependencies_live(device, *command)) return false;
        if (command->type == osvgpu_recorded_command_type::execute) {
            for (uint32_t i = 0; i < command->secondary_count; ++i)
                if (!command_buffer_descriptor_dependencies_live(device,
                        command->secondary_buffers[i])) return false;
        }
    }
    return true;
}

static VKAPI_ATTR VkResult VKAPI_CALL end_command_buffer(VkCommandBuffer buffer)
{
    if (!buffer || !buffer->live || buffer->state != osvgpu_command_state::recording)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (in_render_scope(buffer->draw_state)) buffer->bad_command = true;
    finish_inherited_recording(buffer);
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    if (buffer->graphics_target || buffer->query_pool || buffer->conditional)
        buffer->bad_command = true;
    if (!buffer->bad_command && !command_buffer_descriptor_dependencies_live(
            buffer->owner, buffer)) buffer->bad_command = true;
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    // Do not overwrite an invalidation made by another pool's thread.
    osvgpu_command_state expected = osvgpu_command_state::recording;
    if (buffer->state.compare_exchange_strong(expected, !buffer->bad_command ?
            osvgpu_command_state::executable : osvgpu_command_state::invalid) &&
        !buffer->bad_command)
        return VK_SUCCESS;
    return buffer->recording_error != VK_SUCCESS ?
        buffer->recording_error : VK_ERROR_INITIALIZATION_FAILED;
}

static void release_submission_staging(VkDevice device, osvgpu_submission &submission)
{
    while (submission.head) {
        auto *staging = submission.head;
        submission.head = staging->next;
        if (staging->allocation && osvgpu_destroy_wddm_buffer(
                device->transfer->backend.device, staging->allocation,
                transfer_calls()) != STATUS_SUCCESS) {
            staging->pending->allocation = staging->allocation;
            staging->pending->backing = staging->backing;
            defer_staging_destroy(device->transfer, staging->pending);
        } else {
            if (staging->backing) VirtualFree(staging->backing, 0, MEM_RELEASE);
            std::free(staging->pending);
        }
        std::free(staging);
    }
    submission.tail = submission.cursor = nullptr;
}

#include "vulkan/spirv_push_upload.inc"

static VkResult prepare_staged_command(VkDevice device, osvgpu_submission &submission,
    VkRecordedCommand *command)
{
    const bool self_image_copy = command->type == osvgpu_recorded_command_type::image_copy &&
        command->image == command->image2;
    const bool clear_image = command->type == osvgpu_recorded_command_type::clear_image;
    // A blit's staging bytes are written when it executes.
    const bool image_blit = command->type == osvgpu_recorded_command_type::image_blit;
    bool resolve_scratch = false;
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    resolve_scratch = command->type == osvgpu_recorded_command_type::image_resolve && command->d16_resolve;
#endif
    if ((command->type != osvgpu_recorded_command_type::update &&
        command->type != osvgpu_recorded_command_type::fill && !self_image_copy && !clear_image &&
        !image_blit && !resolve_scratch && !command->resolve_staged && !command->d24s8_read_aspect) || !command->size) return VK_SUCCESS;
    const VkDeviceSize rounded = (command->size + 4095u) & ~VkDeviceSize(4095u);
    if (rounded > osvgpu_wddm_max_buffer_bytes || rounded > UINT_MAX)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto *staging = allocate_submission_staging(submission, command);
    if (!staging) return VK_ERROR_OUT_OF_HOST_MEMORY;
    staging->backing = VirtualAlloc(nullptr, static_cast<SIZE_T>(rounded),
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!staging->backing) return VK_ERROR_OUT_OF_HOST_MEMORY;
    staging->bytes = static_cast<UINT>(rounded);
    auto *bytes = static_cast<unsigned char *>(staging->backing);
    if (clear_image) {
        const uint32_t texel = transfer_texel_bytes(command->image);
        for (VkDeviceSize offset = 0; offset < command->size; offset += texel)
            std::memcpy(bytes + offset, command->clear_texel, texel);
    } else if (command->type == osvgpu_recorded_command_type::update)
        std::memcpy(bytes, command->payload, static_cast<size_t>(command->size));
    else if (!self_image_copy && !image_blit && !resolve_scratch && !command->resolve_staged && !command->d24s8_read_aspect)
        for (VkDeviceSize offset = 0; offset < command->size; offset += sizeof(uint32_t))
            std::memcpy(bytes + offset, &command->fill_value, sizeof(uint32_t));
    bool owned = false;
    const NTSTATUS status = command->resolve_staged ?
        osvgpu_create_wddm_rgba8_attachment(device->transfer->backend.device,
            staging->backing, staging->bytes, command->image2->extent.width,
            command->image2->extent.height, staging->allocation, owned, transfer_calls()) :
        osvgpu_create_wddm_buffer(device->transfer->backend.device, staging->backing,
            staging->bytes, staging->allocation, owned, transfer_calls());
    if (!owned) staging->allocation = 0;
    if (status != STATUS_SUCCESS || !owned || !staging->allocation)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    MemoryBarrier();
    return VK_SUCCESS;
}

static VkResult prepare_staged_stream(VkDevice device, osvgpu_submission &submission,
    VkCommandBuffer buffer)
{
    for (VkRecordedCommand *command = buffer->commands; command; command = command->next) {
        if (command->type == osvgpu_recorded_command_type::execute) {
            for (uint32_t i = 0; i < command->secondary_count; ++i) {
                const VkResult result = prepare_staged_stream(device, submission,
                    command->secondary_buffers[i]);
                if (result != VK_SUCCESS) return result;
            }
        } else {
            const VkResult result = prepare_staged_command(device, submission, command);
            if (result != VK_SUCCESS) return result;
        }
    }
    return VK_SUCCESS;
}

static VkResult prepare_all_staged_commands(VkDevice device, osvgpu_submission &submission,
    uint32_t count, const VkSubmitInfo *submits)
{
    for (uint32_t i = 0; i < count; ++i)
        for (uint32_t j = 0; j < submits[i].commandBufferCount; ++j)
            if (const VkResult result = prepare_staged_stream(device, submission,
                    submits[i].pCommandBuffers[j]); result != VK_SUCCESS) {
                release_submission_staging(device, submission);
                return result;
            }
    VkResult push_result = upload_graphics_push(device, submission);
    if (push_result == VK_SUCCESS) push_result = prepare_uniform_copies(device, submission);
    if (push_result != VK_SUCCESS) {
        release_submission_staging(device, submission);
        return push_result;
    }
    submission.cursor = submission.head;
    return VK_SUCCESS;
}

static osvgpu_submission_staging *take_staging(osvgpu_submission &submission,
    VkRecordedCommand *command)
{
    auto *staging = submission.cursor;
    if (!staging || staging->command != command) return nullptr;
    submission.cursor = staging->next;
    return staging;
}

static void release_submission_layouts(osvgpu_submission &submission, bool retire);

static void release_submission_commands(osvgpu_submission &submission, bool retire);

static VkResult fail_submission_after_work(VkDevice device, osvgpu_submission &submission)
{
    release_submission_staging(device, submission);
    AcquireSRWLockExclusive(&device->sync_lock);
    device->lost = true;
    device->queue_busy = false;
    device->queue_deferred = false;
#ifdef OSVGPU_WDDM_FIXTURE
    const bool owns_timeline_progress = !device->timeline_progressing;
    progress_timeline_queue(device);
#endif
    release_submission_layouts(submission, false);
    release_submission_commands(submission, false);
    release_submit_reservations(submission);
    WakeAllConditionVariable(&device->sync_changed);
#ifdef OSVGPU_WDDM_FIXTURE
    if (owns_timeline_progress) finish_timeline_progress(device);
#endif
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_ERROR_DEVICE_LOST;
}

// The queue worker owns the backing while the submission pins the image.
static NTSTATUS ensure_tiled_color(VkDevice device, VkImage image)
{
    if (image->tiled_color) return STATUS_SUCCESS;
    osvgpu_mip_layout layout{};
    if (osvgpu_mip_layout_make(image->extent.width, image->extent.height, 1, &layout))
        return STATUS_INVALID_PARAMETER;
    auto *tiled = static_cast<osvgpu_pending_staging *>(std::calloc(1, sizeof(osvgpu_pending_staging)));
    if (!tiled) return STATUS_NO_MEMORY;
    osvgpu_umd_resource_desc desc{};
    desc.width = image->extent.width;
    desc.height = image->extent.height;
    desc.pitch = layout.levels[0].row_bytes;
    desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    desc.allocation_bytes = (layout.bytes + 4095u) & ~4095u;
    tiled->backing = VirtualAlloc(nullptr, desc.allocation_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!tiled->backing) {
        std::free(tiled);
        return STATUS_NO_MEMORY;
    }
    auto *owner = device->transfer;
    bool owned = false;
    const NTSTATUS status = osvgpu_create_wddm_linear_allocation(owner->backend.device,
        tiled->backing, desc, tiled->allocation, owned, transfer_calls());
    if (status == STATUS_SUCCESS) {
        image->tiled_color = tiled;
    } else if (tiled->allocation && osvgpu_destroy_wddm_buffer(owner->backend.device,
            tiled->allocation, transfer_calls()) != STATUS_SUCCESS) {
        defer_staging_destroy(owner, tiled);
    } else {
        VirtualFree(tiled->backing, 0, MEM_RELEASE);
        std::free(tiled);
    }
    return status;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" NTSTATUS osvgpu_vulkan_fixture_ensure_tiled_color(VkDevice device, VkImage image)
{
    return ensure_tiled_color(device, image);
}
#endif

static NTSTATUS execute_staged_command(VkDevice device, VkRecordedCommand *command,
    osvgpu_submission_staging *staging)
{
    if (!command->size) return STATUS_SUCCESS;
    if (!command->destination || !command->destination->allocation ||
        !staging || !staging->allocation || !staging->backing)
        return STATUS_INVALID_HANDLE;
    VkDeviceSize destination_bytes = 0;
    if (!round_buffer_requirements(command->destination->size, destination_bytes,
            buffer_capacity(device, command->destination->usage)) ||
        destination_bytes > UINT_MAX)
        return STATUS_INVALID_PARAMETER;
    VkDeviceSize completed = 0;
    while (completed < command->size) {
        const VkDeviceSize remaining = command->size - completed;
        const UINT chunk = static_cast<UINT>(remaining > OSVGPU_VULKAN_COPY_CHUNK_BYTES ?
            OSVGPU_VULKAN_COPY_CHUNK_BYTES : remaining);
        if (completed > UINT_MAX || command->offset > UINT_MAX - completed)
            return STATUS_INVALID_PARAMETER;
        const NTSTATUS status = osvgpu_submit_wddm_buffer_copy(
            device->transfer->backend, transfer_calls(), staging->allocation,
            staging->bytes, command->destination->allocation,
            static_cast<UINT>(destination_bytes), static_cast<UINT>(completed),
            static_cast<UINT>(command->offset + completed), chunk);
        if (status != STATUS_SUCCESS) return status;
        completed += chunk;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS submit_copy_line(VkDevice device, VkBuffer source, VkDeviceSize source_offset,
    VkBuffer destination, VkDeviceSize destination_offset, VkDeviceSize bytes)
{
    while (bytes) {
        if (source_offset > UINT_MAX || destination_offset > UINT_MAX)
            return STATUS_INVALID_PARAMETER;
        const UINT chunk = static_cast<UINT>(bytes > OSVGPU_VULKAN_COPY_CHUNK_BYTES ?
            OSVGPU_VULKAN_COPY_CHUNK_BYTES : bytes);
        const NTSTATUS status = osvgpu_submit_wddm_buffer_copy(device->transfer->backend,
            transfer_calls(), source->allocation, static_cast<UINT>(source->size),
            destination->allocation, static_cast<UINT>(destination->size),
            static_cast<UINT>(source_offset), static_cast<UINT>(destination_offset), chunk,
            source->optimal_color_desc.format || destination->optimal_color_desc.format);
        if (status != STATUS_SUCCESS) return status;
        source_offset += chunk;
        destination_offset += chunk;
        bytes -= chunk;
    }
    return STATUS_SUCCESS;
}

// A GOB row is contiguous only within each 16-byte sector. Split at
// either endpoint's sector boundary; linear endpoints have no such boundary.
static NTSTATUS submit_image_row(VkDevice device,
    VkBuffer src, VkImage src_image, uint32_t sx, uint32_t sy, VkDeviceSize src_offset,
    VkBuffer dst, VkImage dst_image, uint32_t dx, uint32_t dy, VkDeviceSize dst_offset,
    uint32_t width, uint32_t texel, uint32_t src_mip = 0, uint32_t dst_mip = 0,
    uint32_t src_plane = 0, uint32_t dst_plane = 0)
{
    while (width) {
        uint32_t count = width;
        if (!color_row_span(src_image, sx, sy, texel, src_offset, count, src_mip, src_plane) ||
            !color_row_span(dst_image, dx, dy, texel, dst_offset, count, dst_mip, dst_plane))
            return STATUS_INVALID_PARAMETER;
        const NTSTATUS status = submit_copy_line(device, src, src_offset, dst, dst_offset,
            count * texel);
        if (status != STATUS_SUCCESS) return status;
        width -= count;
        sx += count;
        dx += count;
        src_offset += count * texel;
        dst_offset += count * texel;
    }
    return STATUS_SUCCESS;
}

// Calls read with the CPU address of a color attachment's texels, whose rows are
// image->row_pitch apart. Every earlier packet has been waited for.
template <typename Read>
static NTSTATUS read_color_attachment(VkDevice device, VkImage image, Read read,
    uint32_t layer = 0)
{
    VkBuffer linear = image_layer_storage(image, layer);
    if (!linear || !linear->allocation) return STATUS_INVALID_HANDLE;
    auto &backend = device->transfer->backend;
    D3DKMT_LOCK lock{};
    lock.hDevice = backend.device;
    lock.hAllocation = linear->allocation;
    lock.Flags.ReadOnly = 1;
    lock.Flags.LockEntire = 1;
    NTSTATUS status = transfer_calls().lock(&lock);
    std::fprintf(stderr, "osvgpu graphics: readback lock NTSTATUS=0x%08lx\n",
        static_cast<unsigned long>(status));
    if (status != STATUS_SUCCESS) return status;
    if (lock.hAllocation) linear->allocation = lock.hAllocation;
    const auto *source = static_cast<const uint8_t *>(lock.pData);
    if (source) read(source);
    const D3DKMT_UNLOCK unlock{backend.device, 1, &linear->allocation};
    status = transfer_calls().unlock(&unlock);
    std::fprintf(stderr, "osvgpu graphics: readback unlock NTSTATUS=0x%08lx\n",
        static_cast<unsigned long>(status));
    return !source && status == STATUS_SUCCESS ? STATUS_INVALID_PARAMETER : status;
}

static void copy_color_attachment_row(VkImage image, uint8_t *destination,
    const uint8_t *source, uint32_t width)
{
#ifdef OSVGPU_GDI_PRESENT
    if (image->format == VK_FORMAT_B8G8R8A8_UNORM) {
        // GDI attachments share the hardware RGBA target. The public copy
        // exposes the Vulkan image's BGRA byte order.
        for (uint32_t x = 0; x < width; ++x)
            linear_convert_texel(VK_FORMAT_R8G8B8A8_UNORM,
                source + x * 4, image->format, destination + x * 4);
        return;
    }
#else
    (void)image;
#endif
    std::memcpy(destination, source, size_t{width} * 4);
}

static NTSTATUS execute_buffer_image_copy(VkDevice device, VkRecordedCommand *command)
{
    const bool to_image = command->type == osvgpu_recorded_command_type::buffer_to_image;
    VkBuffer linear = command->image->storage;
    VkBuffer buffer = to_image ? command->source : command->destination;
    if (!linear || !linear->allocation || !buffer || !buffer->allocation)
        return STATUS_INVALID_HANDLE;
    if (linear_graphics_attachment(command->image)) {
        if (to_image || !buffer->memory || !buffer->memory->backing)
            return STATUS_INVALID_PARAMETER;
        auto *destination = static_cast<uint8_t *>(buffer->memory->backing) + buffer->memory_offset;
        for (uint32_t i = 0; i < command->region_count; ++i) {
            const auto &region = command->image_regions[i];
            const NTSTATUS status = read_color_attachment(device, command->image, [&](const uint8_t *source) {
                const VkDeviceSize row = region.bufferRowLength ?
                    region.bufferRowLength : region.imageExtent.width;
                for (uint32_t y = 0; y < region.imageExtent.height; ++y)
                    copy_color_attachment_row(command->image, destination + region.bufferOffset + y * row * 4,
                        source + (region.imageOffset.y + y) * command->image->row_pitch +
                            region.imageOffset.x * 4, region.imageExtent.width);
            }, region.imageSubresource.baseArrayLayer);
            if (status != STATUS_SUCCESS) return status;
        }
        return STATUS_SUCCESS;
    }
    const VkDeviceSize texel = transfer_texel_bytes(command->image);
    for (uint32_t i = 0; i < command->region_count; ++i) {
        const auto &region = command->image_regions[i];
        const VkDeviceSize buffer_row = region.bufferRowLength ?
            region.bufferRowLength : region.imageExtent.width;
        const VkDeviceSize image_base = image_transfer_offset(command->image,
            region.imageSubresource, region.imageOffset);
        const VkDeviceSize buffer_height = region.bufferImageHeight ?
            region.bufferImageHeight : region.imageExtent.height;
        const uint32_t planes = transfer_plane_count(region.imageSubresource, region.imageExtent);
        for (uint32_t plane = 0; plane < planes; ++plane) {
            for (uint32_t y = 0; y < region.imageExtent.height; ++y) {
                const VkDeviceSize buffer_offset = region.bufferOffset +
                    (plane * buffer_height + y) * buffer_row * texel;
                const VkDeviceSize image_offset = image_base +
                    plane * image_plane_pitch(command->image) + y * command->image->row_pitch;
                const NTSTATUS status = to_image ?
                    submit_image_row(device, buffer, nullptr, 0, 0, buffer_offset,
                        linear, command->image, region.imageOffset.x, region.imageOffset.y + y,
                        image_offset, region.imageExtent.width, texel, 0, region.imageSubresource.mipLevel,
                        0, region.imageSubresource.baseArrayLayer + region.imageOffset.z + plane) :
                    submit_image_row(device, linear, command->image, region.imageOffset.x,
                        region.imageOffset.y + y, image_offset, buffer, nullptr, 0, 0,
                        buffer_offset, region.imageExtent.width, texel, region.imageSubresource.mipLevel,
                        0, region.imageSubresource.baseArrayLayer + region.imageOffset.z + plane);
                if (status != STATUS_SUCCESS) return status;
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS execute_image_copy(VkDevice device, VkRecordedCommand *command,
    osvgpu_submission_staging *staging)
{
    VkImage source_image = command->image;
    VkImage destination_image = command->image2;
    VkBuffer source = source_image ? source_image->storage : nullptr;
    VkBuffer destination = destination_image ? destination_image->storage : nullptr;
    if (!source || !destination || !source->allocation || !destination->allocation)
        return STATUS_INVALID_HANDLE;
    const VkDeviceSize texel = transfer_texel_bytes(source_image);
    if (linear_graphics_attachment(source_image)) {
        // A color attachment is only readable through a CPU lock, so these
        // rows are written by the CPU, into the destination's host memory.
        if (!destination_image->memory || !destination_image->memory->backing)
            return STATUS_INVALID_HANDLE;
        auto *texels = static_cast<uint8_t *>(destination_image->memory->backing) +
            destination->memory_offset;
        MemoryBarrier();
        for (uint32_t i = 0; i < command->region_count; ++i) {
            const auto &region = command->image_copy_regions[i];
            const NTSTATUS status = read_color_attachment(device, source_image,
                [&](const uint8_t *from) {
                for (uint32_t y = 0; y < region.extent.height; ++y) {
                    uint32_t column = 0;
                    while (column < region.extent.width) {
                        const uint32_t dx = region.dstOffset.x + column;
                        const uint32_t dy = region.dstOffset.y + y;
                        VkDeviceSize offset = image_transfer_offset(destination_image,
                            region.dstSubresource, {static_cast<int32_t>(dx), static_cast<int32_t>(dy),
                                region.dstOffset.z});
                        uint32_t count = region.extent.width - column;
                        if (!color_row_span(destination_image, dx, dy, texel, offset, count,
                            region.dstSubresource.mipLevel,
                            region.dstSubresource.baseArrayLayer + region.dstOffset.z))
                            break;
                        copy_color_attachment_row(source_image, texels + offset,
                            from + (static_cast<VkDeviceSize>(region.srcOffset.y) + y) *
                                source_image->row_pitch + (region.srcOffset.x + column) * texel, count);
                        column += count;
                    }
                }
            }, region.srcSubresource.baseArrayLayer);
            if (status != STATUS_SUCCESS) return status;
        }
        MemoryBarrier(); // before a later packet is submitted
        return STATUS_SUCCESS;
    }
    for (uint32_t i = 0; i < command->region_count; ++i) {
        const auto &region = command->image_copy_regions[i];
        const uint32_t planes = transfer_plane_count(region.srcSubresource, region.extent);
        for (uint32_t plane = 0; plane < planes; ++plane) {
            const VkDeviceSize source_base = image_transfer_offset(source_image,
                region.srcSubresource, region.srcOffset) + plane * image_plane_pitch(source_image);
            const VkDeviceSize destination_base = image_transfer_offset(destination_image,
                region.dstSubresource, region.dstOffset) + plane * image_plane_pitch(destination_image);
            const UINT row_bytes = static_cast<UINT>(region.extent.width * texel);
            if (source_image != destination_image) {
                for (uint32_t y = 0; y < region.extent.height; ++y) {
                    const NTSTATUS status = submit_image_row(device,
                        source, source_image, region.srcOffset.x, region.srcOffset.y + y,
                        source_base + static_cast<VkDeviceSize>(y) * source_image->row_pitch,
                        destination, destination_image, region.dstOffset.x, region.dstOffset.y + y,
                        destination_base + static_cast<VkDeviceSize>(y) * destination_image->row_pitch,
                        region.extent.width, texel, region.srcSubresource.mipLevel, region.dstSubresource.mipLevel,
                        region.srcSubresource.baseArrayLayer + region.srcOffset.z + plane,
                        region.dstSubresource.baseArrayLayer + region.dstOffset.z + plane);
                    if (status != STATUS_SUCCESS) return status;
                }
                continue;
            }
            if (!staging || !staging->allocation || !staging->backing ||
                !staging->bytes) return STATUS_INVALID_HANDLE;
            VkBuffer_T staging_storage{};
            VkBuffer staging_buffer = &staging_storage;
            staging_buffer->owner = device;
            staging_buffer->size = staging->bytes;
            staging_buffer->allocation = staging->allocation;
            for (uint32_t y = 0; y < region.extent.height; ++y) {
                const NTSTATUS status = submit_image_row(device,
                    source, source_image, region.srcOffset.x, region.srcOffset.y + y,
                    source_base + static_cast<VkDeviceSize>(y) * source_image->row_pitch,
                    staging_buffer, nullptr, 0, 0, static_cast<VkDeviceSize>(y) * row_bytes,
                    region.extent.width, texel, region.srcSubresource.mipLevel, 0,
                    region.srcSubresource.baseArrayLayer + region.srcOffset.z + plane);
                if (status != STATUS_SUCCESS) return status;
            }
            for (uint32_t y = 0; y < region.extent.height; ++y) {
                const NTSTATUS status = submit_image_row(device,
                    staging_buffer, nullptr, 0, 0, static_cast<VkDeviceSize>(y) * row_bytes,
                    destination, destination_image, region.dstOffset.x, region.dstOffset.y + y,
                    destination_base + static_cast<VkDeviceSize>(y) * destination_image->row_pitch,
                    region.extent.width, texel, 0, region.dstSubresource.mipLevel,
                    0, region.dstSubresource.baseArrayLayer + region.dstOffset.z + plane);
                if (status != STATUS_SUCCESS) return status;
            }
            MemoryBarrier();
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS execute_clear_color_image(VkDevice device, VkRecordedCommand *command,
    osvgpu_submission_staging *staging)
{
    VkImage image = command->image;
    VkBuffer storage = image ? image->storage : nullptr;
    if (!storage || !storage->allocation || !command->size || !staging ||
        !staging->allocation || !staging->backing) return STATUS_INVALID_HANDLE;
    VkBuffer_T source{};
    source.owner = device;
    source.size = staging->bytes;
    source.allocation = staging->allocation;
    const UINT row_bytes = static_cast<UINT>(image->extent.width *
        transfer_texel_bytes(image));
    for (uint32_t y = 0; y < image->extent.height; ++y) {
        NTSTATUS status = submit_image_row(device, &source, nullptr, 0, 0,
            static_cast<VkDeviceSize>(y) * row_bytes, storage, image, 0, y,
            static_cast<VkDeviceSize>(y) * image->row_pitch, image->extent.width,
            transfer_texel_bytes(image));
        if (status != STATUS_SUCCESS) return status;
    }
    return STATUS_SUCCESS;
}

#include "vulkan/image_blit.inc"

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" void osvgpu_vulkan_fixture_observe_event_wait(VkDevice device, HANDLE entered)
{
    AcquireSRWLockExclusive(&device->sync_lock);
    device->event_wait_entered = entered;
    ReleaseSRWLockExclusive(&device->sync_lock);
}
#endif

#include "vulkan/events_queries.inc"
#include "vulkan/host_query_reset.inc"
#include "vulkan/calibrated_timestamps.inc"
#include "vulkan/events2.inc"
#include "vulkan/spirv_compute.inc"
#include "vulkan/query_copy_marker.inc"

#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
// The legacy textured encoders accept the same shader and viewport state.
static bool setup_textured_attachment_draw(osvgpu_wddm_draw &draw,
    const osvgpu_wddm_spirv_render_pass &pass, VkImage color, uint32_t bytes, uint32_t operation)
{
    const auto &programs = pass.draw;
    const auto &state = programs.state;
    if (programs.vertex_inputs != 1 || !state.stride ||
        state.scale[2] != 0x3f800000u || state.offset[2])
        return false;
    draw.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    draw.version = OSVGPU_WDDM_COMMAND_VERSION;
    draw.size = bytes;
    draw.operation = operation;
    draw.vs = 1;
    draw.ps = 2;
    draw.vs_bytes = programs.vertex_bytes;
    draw.ps_bytes = programs.fragment_bytes;
    draw.vs_gprs = programs.vertex_gprs;
    draw.ps_gprs = programs.fragment_gprs;
    draw.width = color->extent.width;
    draw.height = color->extent.height;
    draw.pitch = static_cast<uint32_t>(color->row_pitch);
    draw.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    draw.topology = 4;
    draw.first = state.first_vertex;
    draw.count = state.vertex_count;
    draw.instances = pass.instances;
    draw.flags = OSVGPU_DRAW_SCISSOR | OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT;
    std::memcpy(draw.viewport_scale, state.scale, sizeof(draw.viewport_scale));
    draw.viewport_scale[1] |= 0x80000000u;
    std::memcpy(draw.viewport_offset, state.offset, sizeof(draw.viewport_offset));
    draw.depth_max = 0x3f800000u;
    std::memcpy(draw.scissor, state.scissor, sizeof(draw.scissor));
    draw.buffer_count = draw.attribute_count = 1;
    draw.buffers[0] = {3, 0, state.stride, 0};
    draw.attributes[0] = {0, 0, state.vertex_offsets[0], 2, 0, 0};
    draw.blend.write_mask = 15;
    return true;
}

static NTSTATUS submit_input_attachment_draw(VkDevice device,
    const osvgpu_wddm_spirv_render_pass &pass, VkImage color,
    D3DKMT_HANDLE output, D3DKMT_HANDLE vertex, D3DKMT_HANDLE fragment,
    D3DKMT_HANDLE vertices, const D3DKMT_HANDLE *inputs, uint32_t mask)
{
    osvgpu_wddm_textured_draw packet{};
    if (!mask || !setup_textured_attachment_draw(packet.draw, pass, color, sizeof(packet),
            OSVGPU_WDDM_COMMAND_TEXTURED_DRAW))
        return STATUS_INVALID_PARAMETER;
    packet.textures.srv_mask[1][0] = mask;
    D3DKMT_HANDLE handles[4 + OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS] = {
        output, vertex, fragment, vertices};
    uint32_t count = 4;
    for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
        if (!(mask & (1u << slot))) continue;
        if (!inputs[slot]) return STATUS_INVALID_HANDLE;
        packet.textures.allocations[1][slot] = count;
        handles[count++] = inputs[slot];
    }
    return osvgpu_submit_wddm_packet(device->transfer->backend, transfer_calls(),
        &packet, sizeof(packet), handles, count, 0);
}

static NTSTATUS submit_multi_color_draw(VkDevice device,
    const osvgpu_wddm_spirv_render_pass &pass, VkImage color,
    D3DKMT_HANDLE output, D3DKMT_HANDLE vertex, D3DKMT_HANDLE fragment,
    D3DKMT_HANDLE vertices, const D3DKMT_HANDLE *extra, uint32_t color_count)
{
    osvgpu_wddm_textured_mrt_draw packet{};
    auto &mrt = packet.draw.mrt;
    if (color_count < 2 || color_count > 4 ||
        !setup_textured_attachment_draw(mrt.draw, pass, color, sizeof(packet),
            OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW))
        return STATUS_INVALID_PARAMETER;
    mrt.target_count = color_count;
    D3DKMT_HANDLE handles[7] = {output, vertex, fragment, vertices};
    uint64_t writable = 1;
    for (uint32_t i = 0; i < color_count - 1; ++i) {
        if (!extra[i]) return STATUS_INVALID_HANDLE;
        const uint32_t ref = 4 + i;
        handles[ref] = extra[i];
        mrt.additional_targets[i] = ref;
        mrt.additional_blend[i].write_mask = 15;
        writable |= UINT64_C(1) << ref;
    }
    return osvgpu_submit_wddm_packet_mask(device->transfer->backend, transfer_calls(),
        &packet, sizeof(packet), handles, color_count + 3, writable);
}
#endif

// Executes one direct draw. "record" is the recorded command that submission
// state (uniform resources) refers to; "values" equals it, or is a copy of it
// that holds the parameters of one indirect draw (vulkan/draw_indirect.inc).
// The copy keeps every other field, the fragment restriction among them.
static NTSTATUS submit_graphics_view(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand *record, const VkRecordedCommand &values, uint32_t view)
{
    const VkRecordedCommand *command = &values;
    NTSTATUS status = STATUS_SUCCESS;
    VkImage image = VK_NULL_HANDLE, depth = VK_NULL_HANDLE;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    VkImage inputs[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS]{};
    VkImage extra_colors[3]{};
#endif
    for (auto *pin = submission.resources; pin; pin = pin->next) {
        if (!pin->image) continue;
        auto candidate = static_cast<VkImage>(pin->object);
        if (candidate->graphics_id == command->draw_image_id) image = candidate;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        for (uint32_t slot = 1; slot < command->draw_color_count; ++slot)
            if (candidate->graphics_id == command->draw_extra_colors[slot - 1])
                extra_colors[slot - 1] = candidate;
        for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot)
            if ((command->draw_input_mask & (1u << slot)) &&
                candidate->graphics_id == command->draw_inputs[slot].image)
                inputs[slot] = candidate;
#endif
        if (command->draw_depth_id && candidate->graphics_id == command->draw_depth_id)
            depth = candidate;
    }
    if (!image || (command->draw_depth_id && !depth)) return STATUS_INVALID_HANDLE;
    const VkBuffer color = image_layer_storage(image, command->draw_base_layer + view);
    if (!color) return STATUS_INVALID_HANDLE;
    const VkBuffer depth_storage = depth ? image_layer_storage(depth, command->draw_depth_base_layer + view) : nullptr;
    if (depth && !depth_storage) return STATUS_INVALID_HANDLE;
    if (command->draw_depth_clear) {
        if (depth->format == VK_FORMAT_D24_UNORM_S8_UINT)
            return osvgpu_submit_wddm_depth_stencil_clear(device->transfer->backend,
                transfer_calls(), depth->storage->allocation, command->draw_depth_value,
                command->draw_stencil_value, command->draw_depth_aspects, command->draw_state.scissor);
        return osvgpu_submit_wddm_depth_clear(device->transfer->backend, transfer_calls(),
            depth_storage->allocation, command->draw_depth_value, command->draw_state.scissor);
    }
    auto *pipeline = command->pipeline;
    osvgpu_wddm_spirv_render_pass packet{};
    packet.draw.state = command->draw_state;
    uint32_t program_offset = 0;
    if (pipeline) {
        packet.draw = pipeline->draw_packet;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
        if (pipeline->pipeline_view_mask) {
            packet.draw = pipeline->view_packets[view];
            program_offset = 2 * view;
        }
#endif
        packet.draw.state = command->draw_state;
        packet.instances = command->draw_instances;
        const auto extent = image->extent;
        packet.draw.state.scissor[2] = std::min(packet.draw.state.scissor[2],
            static_cast<int32_t>(extent.width));
        packet.draw.state.scissor[3] = std::min(packet.draw.state.scissor[3],
            static_cast<int32_t>(extent.height));
        if (!packet.draw.state.scale[0] || !(packet.draw.state.scale[1] & 0x7fffffffu) ||
            packet.draw.state.scissor[2] <= packet.draw.state.scissor[0] ||
            packet.draw.state.scissor[3] <= packet.draw.state.scissor[1])
            packet.draw.state.vertex_count = 0;
    }
    const bool attachment_work = attachment_work_enabled(device);
    if (attachment_work && pipeline && !packet.draw.state.vertex_count) return STATUS_SUCCESS;
    if (command->draw_fragment.no_coverage) return STATUS_SUCCESS;
    std::memcpy(packet.rgba, command->draw_clear, sizeof(packet.rgba));
    auto *uniform = submission.uniform_draws;
    while (uniform && uniform->command != record) uniform = uniform->next;
    if (uniform) copy_uniform_ranges(*uniform);
    osvgpu_wddm_spirv_instance_draw instance{};
    if (pipeline && (pipeline->per_instance || pipeline->draw_ids)) {
        instance.first_instance = command->draw_first_instance;
        instance.vertex_bytes = static_cast<uint32_t>(command->draw_vertex_bytes);
        instance.per_instance = pipeline->per_instance;
        instance.draw_ids = pipeline->draw_ids != 0;
        if (instance.draw_ids) {
            if (!uniform || !uniform->draw_ids || !uniform->draw_id_backing)
                return STATUS_INVALID_PARAMETER;
            const uint32_t ids[] = {
                command->draw_indices ? static_cast<uint32_t>(command->draw_index.vertex_offset)
                    : command->draw_state.first_vertex,
                command->draw_first_instance,
                command->draw_ordinal,
            };
            std::memcpy(uniform->draw_id_backing, ids, sizeof(ids));
            MemoryBarrier();
        }
    }
    const bool packed = depth && depth->format == VK_FORMAT_D24_UNORM_S8_UINT;
    // Recording refuses these (d24s8_draw_supported); command 48 cannot express them.
    if (packed && pipeline && !d24s8_draw_supported(true, pipeline->per_instance,
            pipeline->draw_ids, command->draw_first_instance, packet.instances))
        return STATUS_NOT_SUPPORTED;
    const bool depth_test = command->draw_depth_compare || command->draw_stencil_test;
    if (depth_test && packet.draw.state.vertex_count < 3) return STATUS_SUCCESS;
    // One packet, or with a discard rectangle test one for each box of
    // the passing part of the scissor. No box passes: nothing is sent.
    osvgpu_fragment_box boxes[osvgpu_max_fragment_boxes];
    const auto &fragment = command->draw_fragment;
    auto *scissor = packet.draw.state.scissor;
    // The packets write all four channels. Keep a copy of the whole
    // scissor box when the color mask protects any of them.
    if (depth_test && image->optimal_color_layout.count && fragment.preserve_channels)
        return STATUS_NOT_SUPPORTED;
    osvgpu_preserved_channels preserved;
    if (fragment.preserve_channels && packet.draw.state.vertex_count &&
        !preserved.save(static_cast<unsigned char *>(image->memory->backing) +
            color->memory_offset, static_cast<size_t>(image->row_pitch),
            packet.draw.state.scissor, fragment.preserve_channels))
        return STATUS_NO_MEMORY;
    const uint32_t box_count = fragment.discard_enabled ?
        osvgpu_discard_boxes({scissor[0], scissor[1], scissor[2], scissor[3]},
            fragment.discard_rectangles, fragment.discard_count,
            fragment.discard_mode, boxes) : 1;
    for (uint32_t box = 0; box < box_count && status == STATUS_SUCCESS; ++box) {
        if (fragment.discard_enabled) {
            scissor[0] = boxes[box].x0;
            scissor[1] = boxes[box].y0;
            scissor[2] = boxes[box].x1;
            scissor[3] = boxes[box].y1;
        }
        if (pipeline && packed && image->samples == VK_SAMPLE_COUNT_4_BIT) {
            if (!device->transfer->backend.rgba8_msaa4 || depth->samples != VK_SAMPLE_COUNT_4_BIT ||
                !command->source || uniform || command->draw_indices ||
                osvgpu_spirv_depth_bias_present(&command->draw_depth_bias))
                return STATUS_NOT_SUPPORTED;
            osvgpu_wddm_spirv_depth_stencil_draw stencil{
                {packet.draw, 1, depth_test ? command->draw_depth_compare :
                    uint32_t(VK_COMPARE_OP_ALWAYS) + 1, command->draw_depth_write},
                command->draw_stencil_test, command->draw_stencil_front_ccw,
                command->draw_stencil[0], command->draw_stencil[1]};
            stencil.depth.draw.state.vertex_count = 3;
            for (uint32_t draw_instance = 0; draw_instance < packet.instances; ++draw_instance) {
                for (uint32_t ordinal = 0; ordinal < packet.draw.state.vertex_count / 3; ++ordinal) {
                    stencil.depth.draw.state.first_vertex = packet.draw.state.first_vertex + ordinal * 3;
                    const NTSTATUS draw = osvgpu_submit_wddm_depth_stencil_draw(device->transfer->backend,
                        transfer_calls(), stencil, image->storage->allocation,
                        pipeline->graphics_storage[0]->allocation,
                        pipeline->graphics_storage[1]->allocation,
                        command->source->allocation, depth->storage->allocation, 0);
                    if (draw != STATUS_SUCCESS) return draw;
                }
            }
            continue;
        }
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
        if (pipeline && image->samples == VK_SAMPLE_COUNT_4_BIT && depth) {
            if (!depth_test || !depth || depth->samples != VK_SAMPLE_COUNT_4_BIT ||
                !command->source || uniform || instance.vertex_bytes ||
                command->draw_indices || osvgpu_spirv_depth_bias_present(&command->draw_depth_bias))
                return STATUS_NOT_SUPPORTED;
            osvgpu_wddm_spirv_depth_draw draw{packet.draw, packet.instances,
                command->draw_depth_compare, command->draw_depth_write};
            return osvgpu_submit_wddm_depth_draw(device->transfer->backend, transfer_calls(), draw,
                color->allocation, pipeline->graphics_storage[program_offset]->allocation,
                pipeline->graphics_storage[program_offset + 1]->allocation, command->source->allocation,
                depth_storage->allocation, 0);
        }
#endif
        if (depth_test && (image->optimal_color_layout.count ||
                (uniform && uniform->textures.texture_count))) {
            if (!device->transfer->backend.sampled_d16 || !image->optimal_color_layout.count ||
                !depth_storage || packed || !uniform || !uniform->textures.texture_count ||
                !pipeline || !command->source || command->draw_indices || instance.vertex_bytes ||
                uniform->draw_ids ||
                packet.instances != 1 ||
                osvgpu_spirv_depth_bias_present(&command->draw_depth_bias))
                return STATUS_NOT_SUPPORTED;
            const uint32_t control = 5u | (command->draw_depth_compare << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
                (command->draw_depth_write ? OSVGPU_DRAW_DEPTH_WRITE : 0u);
            status = osvgpu_submit_wddm_spirv_render_pass(device->transfer->backend, transfer_calls(),
                packet, color->allocation, pipeline->graphics_storage[program_offset]->allocation,
                pipeline->graphics_storage[program_offset + 1]->allocation, command->source->allocation,
                0, {}, attachment_work, uniform->bindings, uniform->allocations,
                &command->draw_raster, &command->draw_output,
                {}, 0, &uniform->textures, depth_storage->allocation, control);
            continue;
        }
        if (depth_test) {
            status = ensure_tiled_color(device, image);
            if (status != STATUS_SUCCESS) return status;
            if (instance.vertex_bytes) {
                osvgpu_wddm_spirv_depth_instance_draw draw{};
                draw.draw.draw.depth = {packet.draw, packet.instances,
                    command->draw_depth_compare, command->draw_depth_write};
                draw.draw.bias = command->draw_depth_bias;
                if (command->draw_indices) draw.index = command->draw_index;
                draw.first_instance = instance.first_instance;
                draw.vertex_bytes = instance.vertex_bytes;
                draw.per_instance = instance.per_instance;
                draw.draw_ids = instance.draw_ids;
                status = osvgpu_submit_wddm_depth_instance_draw(device->transfer->backend,
                    transfer_calls(), draw, image->tiled_color->allocation,
                    pipeline->graphics_storage[program_offset]->allocation,
                    pipeline->graphics_storage[program_offset + 1]->allocation, command->source->allocation,
                    depth_storage->allocation, color->allocation,
                    command->draw_indices ? command->draw_indices->allocation : 0,
                    uniform ? uniform->bindings : nullptr, uniform ? uniform->allocations : nullptr,
                    uniform ? uniform->draw_ids : 0);
                continue;
            }
            const uint32_t triangles = packet.draw.state.vertex_count / 3;
            osvgpu_wddm_spirv_depth_draw draw{packet.draw, 1,
                command->draw_depth_compare, command->draw_depth_write};
            draw.draw.state.vertex_count = 3;
            // The private packet admits one triangle. Preserve the draw's
            // primitive and instance order across its bounded submissions.
            for (uint32_t instance = 0; instance < packet.instances; ++instance) {
                for (uint32_t triangle = 0; triangle < triangles; ++triangle) {
                    draw.draw.state.first_vertex = packet.draw.state.first_vertex + triangle * 3;
                    if (packed) {
                        osvgpu_wddm_spirv_depth_stencil_draw stencil{
                            draw, command->draw_stencil_test, command->draw_stencil_front_ccw,
                            command->draw_stencil[0],
                            command->draw_stencil[1]};
                        status = osvgpu_submit_wddm_depth_stencil_draw(device->transfer->backend,
                            transfer_calls(), stencil, image->tiled_color->allocation,
                            pipeline->graphics_storage[program_offset]->allocation,
                            pipeline->graphics_storage[program_offset + 1]->allocation, command->source->allocation,
                            depth_storage->allocation, color->allocation);
                    } else status = osvgpu_submit_wddm_depth_draw(device->transfer->backend, transfer_calls(), draw,
                        image->tiled_color->allocation, pipeline->graphics_storage[program_offset]->allocation,
                        pipeline->graphics_storage[program_offset + 1]->allocation, command->source->allocation,
                        depth_storage->allocation, color->allocation,
                        uniform ? uniform->bindings : nullptr, uniform ? uniform->allocations : nullptr,
                        command->draw_depth_bias);
                    if (status != STATUS_SUCCESS) return status;
                }
            }
            continue;
        }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (command->draw_color_count > 1) {
            if (!pipeline || command->draw_input_mask) return STATUS_INVALID_PARAMETER;
            D3DKMT_HANDLE extra[3]{};
            for (uint32_t slot = 1; slot < command->draw_color_count; ++slot) {
                if (!extra_colors[slot - 1]) return STATUS_INVALID_HANDLE;
                const auto layer = image_layer_storage(extra_colors[slot - 1],
                    command->draw_extra_base_layers[slot - 1] + view);
                if (!layer || !layer->allocation) return STATUS_INVALID_HANDLE;
                extra[slot - 1] = layer->allocation;
            }
            status = submit_multi_color_draw(device, packet, image, color->allocation,
                pipeline->graphics_storage[program_offset]->allocation,
                pipeline->graphics_storage[program_offset + 1]->allocation,
                command->source->allocation, extra, command->draw_color_count);
            continue;
        }
        if (command->draw_input_mask) {
            if (!pipeline) return STATUS_INVALID_HANDLE;
            D3DKMT_HANDLE handles[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS]{};
            for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
                if (!(command->draw_input_mask & (1u << slot))) continue;
                const auto storage = inputs[slot] ? image_layer_storage(inputs[slot],
                    command->draw_inputs[slot].base_layer + view) : nullptr;
                if (!storage || !storage->allocation) return STATUS_INVALID_HANDLE;
                handles[slot] = storage->allocation;
            }
            status = submit_input_attachment_draw(device, packet, image, color->allocation,
                pipeline->graphics_storage[program_offset]->allocation,
                pipeline->graphics_storage[program_offset + 1]->allocation,
                command->source->allocation, handles, command->draw_input_mask);
            fprintf(stderr, "osvgpu graphics: input attachment draw NTSTATUS=0x%08lx\n",
                static_cast<unsigned long>(status));
            continue;
        }
#endif
        if (pipeline && !packet.draw.vertex_inputs && pipeline->draw_ids == OSVGPU_SPIRV_VERTEX_INDEX) {
            // The VS reads firstVertex from its reserved constant slot. The
            // hardware supplies the draw-relative ID, with no vertex fetch.
            if (!uniform || !uniform->draw_ids || !device->transfer->backend.vertex_index_draw)
                return STATUS_NOT_SUPPORTED;
            osvgpu_wddm_spirv_output_draw work{};
            auto &out = work.draw.draw.work.pass;
            out = packet;
            out.draw.magic = OSVGPU_WDDM_COMMAND_MAGIC;
            out.draw.version = OSVGPU_WDDM_COMMAND_VERSION;
            out.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW;
            out.draw.size = sizeof(work);
            work.draw.draw.draw_refs = 3;
            work.draw.draw.uniform[0] = {3, OSVGPU_SPIRV_DRAW_CBUF, 0, OSVGPU_SPIRV_UNIFORM_ALIGNMENT};
            work.draw.raster = command->draw_raster;
            work.output = command->draw_output;
            D3DKMT_HANDLE refs[] = {color->allocation, pipeline->graphics_storage[program_offset]->allocation,
                pipeline->graphics_storage[program_offset + 1]->allocation, uniform->draw_ids};
            status = osvgpu_submit_wddm_packet(device->transfer->backend, transfer_calls(), &work, sizeof(work), refs, 4, 0);
            continue;
        }
        const bool output = command->draw_uses_output ||
            (pipeline && image->optimal_color_layout.count);
        status = osvgpu_submit_wddm_spirv_render_pass(device->transfer->backend,
            transfer_calls(), packet, color->allocation,
            pipeline ? pipeline->graphics_storage[program_offset]->allocation : 0,
            pipeline ? pipeline->graphics_storage[program_offset + 1]->allocation : 0,
            pipeline ? command->source->allocation : 0,
            packet.draw.state.vertex_count && command->draw_indices ? command->draw_indices->allocation : 0,
            command->draw_index, attachment_work,
            uniform ? uniform->bindings : nullptr, uniform ? uniform->allocations : nullptr,
            command->draw_uses_raster || output ? &command->draw_raster : nullptr,
            output ? &command->draw_output : nullptr,
            instance, uniform ? uniform->draw_ids : 0,
            uniform && uniform->textures.texture_count ? &uniform->textures : nullptr);
        fprintf(stderr, "osvgpu graphics: draw NTSTATUS=0x%08lx\n",
            static_cast<unsigned long>(status));
    }
    // After a failed or timed out packet the GPU may still be writing.
    if (status == STATUS_SUCCESS) preserved.restore();
    return status;
}

static NTSTATUS submit_graphics_draw(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand *record, const VkRecordedCommand &values)
{
    const uint32_t mask = values.draw_view_mask ? values.draw_view_mask : 1;
    auto &backend = device->transfer->backend;
    const auto pool = submission.active_query;
    const bool count = pool && pool->report && values.pipeline;
    uint32_t index = 0;
    for (uint32_t view = 0; view < osvgpu_color_attachment_layers; ++view) {
        if (!(mask & (1u << view))) continue;
        if (count) {
            backend.occlusion_allocation = pool->report->allocation;
            backend.occlusion_report = pool->report->backing;
            backend.occlusion_samples = 0;
        }
        const NTSTATUS status = submit_graphics_view(device, submission, record, values, view);
        if (count) {
            const uint32_t slot = submission.occlusion_count == 1 ? 0 : index;
            if (slot < submission.occlusion_count && status == STATUS_SUCCESS)
                submission.occlusion_samples[slot] += backend.occlusion_samples;
            backend.occlusion_allocation = 0;
            backend.occlusion_report = nullptr;
        }
        if (status != STATUS_SUCCESS) return status;
        ++index;
    }
    return STATUS_SUCCESS;
}

#include "vulkan/draw_indirect.inc"
#include "vulkan/dispatch_indirect.inc"

static NTSTATUS submit_rgba8_resolve(VkDevice device, VkImage source,
    D3DKMT_HANDLE destination, uint32_t width, uint32_t height,
    const osvgpu_rgba8_resolve_region &region)
{
    const D3DKMT_HANDLE allocations[] = {source->storage->allocation, destination};
    const osvgpu_wddm_rgba8_4x_resolve packet{
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(packet),
        OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE,
        source->extent.width, source->extent.height, width, height, region};
    return osvgpu_submit_wddm_packet(device->transfer->backend, transfer_calls(),
        &packet, sizeof(packet), allocations, 2, 1);
}

// Copies the resolved rectangle from the scratch attachment, whose extent is the
// destination's, into the destination's host memory.
static NTSTATUS copy_resolve_scratch(VkDevice device, osvgpu_submission_staging &scratch,
    VkImage destination, const osvgpu_rgba8_resolve_region &region)
{
    D3DKMT_LOCK lock{};
    lock.hDevice = device->transfer->backend.device;
    lock.hAllocation = scratch.allocation;
    lock.Flags.ReadOnly = 1;
    lock.Flags.LockEntire = 1;
    NTSTATUS status = transfer_calls().lock(&lock);
    if (status != STATUS_SUCCESS) return status;
    if (lock.hAllocation) scratch.allocation = lock.hAllocation;
    const auto layout = osvgpu_wddm_rgba8_attachment_layout(destination->extent.width,
        destination->extent.height);
    const auto *from = static_cast<const uint8_t *>(lock.pData);
    VkBuffer storage = destination->storage;
    if (from && storage->memory && storage->memory->backing) {
        auto *to = static_cast<uint8_t *>(storage->memory->backing) + storage->memory_offset;
        for (uint32_t row = 0; row < region.height; ++row)
            std::memcpy(to + (region.dst_y + row) * destination->row_pitch + region.dst_x * 4ull,
                from + (region.dst_y + row) * static_cast<size_t>(layout.pitch) +
                    region.dst_x * 4ull, region.width * 4ull);
        MemoryBarrier(); // before a later packet reads the destination
    }
    const D3DKMT_UNLOCK unlock{lock.hDevice, 1, &scratch.allocation};
    status = transfer_calls().unlock(&unlock);
    return !from && status == STATUS_SUCCESS ? STATUS_INVALID_PARAMETER : status;
}

static NTSTATUS execute_image_resolve(VkDevice device, VkRecordedCommand &command,
    osvgpu_submission &submission)
{
    const VkImage source = command.image, destination = command.image2;
    auto *regions = static_cast<const osvgpu_rgba8_resolve_region *>(command.payload);
    osvgpu_submission_staging *scratch = nullptr;
    if (command.resolve_staged) {
        scratch = take_staging(submission, &command);
        if (!scratch || !scratch->allocation) return STATUS_NO_MEMORY;
    }
    for (uint32_t i = 0; i < command.region_count; ++i) {
        NTSTATUS status = submit_rgba8_resolve(device, source,
            scratch ? scratch->allocation : destination->storage->allocation,
            destination->extent.width, destination->extent.height, regions[i]);
        if (status == STATUS_SUCCESS && scratch)
            status = copy_resolve_scratch(device, *scratch, destination, regions[i]);
        if (status != STATUS_SUCCESS) return status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS execute_command_stream(VkDevice device, osvgpu_submission &submission,
    VkCommandBuffer buffer, const VkRecordedCommand *pass = nullptr)
{
    // A conditional rendering block never crosses a command buffer boundary.
    bool discard = false;
    for (VkRecordedCommand *command = buffer->commands; command; command = command->next) {
        if (command->type == osvgpu_recorded_command_type::execute) {
            for (uint32_t i = 0; i < command->secondary_count; ++i) {
                const NTSTATUS status = execute_command_stream(device, submission,
                    command->secondary_buffers[i],
                    command->draw_framebuffer_id ? command : nullptr);
                if (status != STATUS_SUCCESS) return status;
            }
            std::memset(buffer->push_constant_stage_valid, 0, sizeof(buffer->push_constant_stage_valid));
            continue;
        }
        if (command->type == osvgpu_recorded_command_type::conditional_begin ||
            command->type == osvgpu_recorded_command_type::conditional_end) {
            discard = command->type == osvgpu_recorded_command_type::conditional_begin &&
                conditional_discards(*command);
            continue;
        }
        if (command->type == osvgpu_recorded_command_type::dispatch && discard) continue;
        if (command->type == osvgpu_recorded_command_type::push_constants) {
            static const VkShaderStageFlags stage_bits[6] = {
                VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
                VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
                VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT
            };
            for (uint32_t stage = 0; stage < 6; ++stage) {
                if (!(command->push_stages & stage_bits[stage])) continue;
                for (uint32_t i = 0; i < command->push_size; ++i) {
                    const uint32_t at = command->push_offset + i;
                    buffer->push_constant_stage_state[stage][at] = command->push_data[i];
                    buffer->push_constant_stage_valid[stage][at] = true;
                }
            }
            continue;
        }
        NTSTATUS status = STATUS_SUCCESS;
        if (command->type == osvgpu_recorded_command_type::dispatch) {
            status = command->deferred ?
                execute_indirect_dispatch(device, submission, *command) :
                execute_compute_dispatch(device, submission, *command);
        } else if (command->type == osvgpu_recorded_command_type::draw) {
            if (command->draw_layout_transition) continue;
            if (command->conditional_applies && discard) continue;
            if (pass) {
                const VkRecordedCommand placed = inherited_draw(*command, *pass);
                status = command->deferred ?
                    execute_indirect_draw(device, submission, command, placed) :
                    submit_graphics_draw(device, submission, command, placed);
            } else {
                status = command->deferred ?
                    execute_indirect_draw(device, submission, command, *command) :
                    submit_graphics_draw(device, submission, command, *command);
            }
        } else if (command->type == osvgpu_recorded_command_type::copy) {
            for (uint32_t r = 0; r < command->region_count && status == STATUS_SUCCESS; ++r) {
                const auto &region = command->regions[r];
                VkDeviceSize completed = 0;
                while (completed < region.size) {
                    const VkDeviceSize left = region.size - completed;
                    const UINT chunk = static_cast<UINT>(left > OSVGPU_VULKAN_COPY_CHUNK_BYTES ?
                        OSVGPU_VULKAN_COPY_CHUNK_BYTES : left);
                    const VkDeviceSize source_offset = region.srcOffset + completed;
                    const VkDeviceSize destination_offset = region.dstOffset + completed;
                    if (source_offset > UINT_MAX || destination_offset > UINT_MAX) {
                        status = STATUS_INVALID_PARAMETER;
                        break;
                    }
                    status = osvgpu_submit_wddm_buffer_copy(device->transfer->backend,
                        transfer_calls(), command->source->allocation,
                        static_cast<UINT>(command->source->size),
                        command->destination->allocation,
                        static_cast<UINT>(command->destination->size),
                        static_cast<UINT>(source_offset),
                        static_cast<UINT>(destination_offset), chunk);
                    if (status != STATUS_SUCCESS) break;
                    completed += chunk;
                }
            }
        } else if (command->type == osvgpu_recorded_command_type::buffer_to_image ||
            command->type == osvgpu_recorded_command_type::image_to_buffer) {
            status = execute_buffer_image_copy(device, command);
        } else if (command->type == osvgpu_recorded_command_type::image_resolve) {
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
            if (command->d16_resolve) {
                auto *scratch = take_staging(submission, command);
                const auto &box = command->draw_state.scissor;
                status = scratch ? osvgpu_submit_wddm_d16_sample_zero(device->transfer->backend,
                    transfer_calls(), command->image->storage->allocation,
                    command->image2->storage->allocation, scratch->allocation, scratch->backing,
                    scratch->bytes, box[0], box[1], box[2] - box[0], box[3] - box[1],
                    command->d24s8_resolve) : STATUS_NO_MEMORY;
            } else
#endif
                status = execute_image_resolve(device, *command, submission);
        } else if (command->type == osvgpu_recorded_command_type::image_copy) {
            status = execute_image_copy(device, command,
                command->image == command->image2 && command->size ?
                    take_staging(submission, command) : nullptr);
        } else if (command->type == osvgpu_recorded_command_type::clear_image) {
            status = execute_clear_color_image(device, command, take_staging(submission, command));
        } else if (command->type == osvgpu_recorded_command_type::clear_depth_image) {
            status = execute_depth_image_clear(device, submission, *command);
        } else if (command->type == osvgpu_recorded_command_type::upload_d16 ||
            command->type == osvgpu_recorded_command_type::readback_d16) {
            status = execute_d16_transfer(device, submission, *command,
                command->d24s8_read_aspect ? take_staging(submission, command) : nullptr);
        } else if (command->type == osvgpu_recorded_command_type::image_blit) {
            status = execute_image_blit(device, command, take_staging(submission, command));
        } else if (command->type == osvgpu_recorded_command_type::update ||
            command->type == osvgpu_recorded_command_type::fill) {
            status = execute_staged_command(device, command,
                command->size ? take_staging(submission, command) : nullptr);
        } else if (command->type == osvgpu_recorded_command_type::set_event ||
            command->type == osvgpu_recorded_command_type::reset_event) {
            AcquireSRWLockExclusive(&device->sync_lock);
            VkEvent event = find_event(device, command->event);
            osvgpu_dependency2 *const retired = event ? change_event_signal(event,
                command->type == osvgpu_recorded_command_type::set_event,
                command->dependency2 ? osvgpu_event_signal::dependency2 :
                    osvgpu_event_signal::command, command->dependency2) : nullptr;
            ReleaseSRWLockExclusive(&device->sync_lock);
            release_dependency2(retired);
            if (!event) status = STATUS_INVALID_HANDLE;
        } else if (command->type == osvgpu_recorded_command_type::wait_events) {
            AcquireSRWLockExclusive(&device->sync_lock);
            for (uint32_t i = 0; i < command->wait_event_count; ++i) {
                for (;;) {
                    VkEvent event = find_event(device, command->wait_events[i]);
                    if (!event) {
                        status = STATUS_INVALID_HANDLE;
                        break;
                    }
                    // Checked again here: a timeline submission is validated
                    // before the work queued ahead of it has run.
                    if (event->signaled && !event_wait_admits(event->signal,
                            event->dependency2, command->wait_dependencies2 ?
                                command->wait_dependencies2[i] : nullptr)) {
                        status = STATUS_UNSUCCESSFUL;
                        break;
                    }
                    if (event->signaled) break;
                    if (device->lost) {
                        status = STATUS_UNSUCCESSFUL;
                        break;
                    }
#ifdef OSVGPU_WDDM_FIXTURE
                    if (device->event_wait_entered) SetEvent(device->event_wait_entered);
#endif
                    if (!SleepConditionVariableSRW(&device->sync_changed,
                            &device->sync_lock, INFINITE, 0)) {
                        status = STATUS_UNSUCCESSFUL;
                        break;
                    }
                }
                if (status != STATUS_SUCCESS) break;
            }
            ReleaseSRWLockExclusive(&device->sync_lock);
            if (status == STATUS_SUCCESS) MemoryBarrier();
        } else if (host_write_command(*command)) {
            status = execute_host_write_command(device, *command);
        } else if (query_command(*command)) {
            status = execute_query_command(device, submission, *command);
        } else {
            MemoryBarrier();
        }
        if (status != STATUS_SUCCESS) return status;
    }
    return STATUS_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" bool osvgpu_vulkan_fixture_execute_push_constants(VkCommandBuffer buffer)
{
    if (!buffer || !buffer->live || buffer->state != osvgpu_command_state::executable)
        return false;
    for (VkRecordedCommand *command = buffer->commands; command; command = command->next)
        if (command->type != osvgpu_recorded_command_type::push_constants) return false;
    osvgpu_submission submission{};
    return execute_command_stream(buffer->owner, submission, buffer) == STATUS_SUCCESS;
}

extern "C" bool osvgpu_vulkan_fixture_push_constant_state(VkCommandBuffer buffer,
    VkShaderStageFlagBits stage, uint32_t offset, uint32_t size, void *out)
{
    if (!buffer || !out || !size || offset > 128 || size > 128 - offset) return false;
    uint32_t index = 6;
    const VkShaderStageFlagBits bits[] = {VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
        VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
    for (uint32_t i = 0; i < 6; ++i) if (stage == bits[i]) index = i;
    if (index == 6) return false;
    for (uint32_t i = 0; i < size; ++i)
        if (!buffer->push_constant_stage_valid[index][offset + i]) return false;
    std::memcpy(out, &buffer->push_constant_stage_state[index][offset], size);
    return true;
}
#endif

static bool image_rows_disjoint(VkDeviceSize a_base, VkDeviceSize a_pitch,
    VkDeviceSize b_base, VkDeviceSize b_pitch, VkDeviceSize a_bytes, uint32_t a_rows,
    VkDeviceSize b_bytes, uint32_t b_rows)
{
    uint32_t a = 0, b = 0;
    while (a < a_rows && b < b_rows) {
        const VkDeviceSize a_start = a_base + static_cast<VkDeviceSize>(a) * a_pitch;
        const VkDeviceSize b_start = b_base + static_cast<VkDeviceSize>(b) * b_pitch;
        const VkDeviceSize a_end = a_start + a_bytes;
        const VkDeviceSize b_end = b_start + b_bytes;
        if (a_start < b_end && b_start < a_end) return false;
        if (a_end <= b_start) ++a;
        else ++b;
    }
    return true;
}

struct transfer_plane_rows {
    VkDeviceSize base, plane_pitch, row_pitch, row_bytes;
    uint32_t rows, planes;
};

static bool transfer_plane_rows_disjoint(const transfer_plane_rows &src,
    const transfer_plane_rows &dst)
{
    for (uint32_t i = 0; i < src.planes; ++i)
        for (uint32_t j = 0; j < dst.planes; ++j)
            if (!image_rows_disjoint(src.base + i * src.plane_pitch, src.row_pitch,
                    dst.base + j * dst.plane_pitch, dst.row_pitch,
                    src.row_bytes, src.rows, dst.row_bytes, dst.rows))
                return false;
    return true;
}

static transfer_plane_rows image_transfer_rows(VkImage image,
    const VkImageSubresourceLayers &layers, const VkOffset3D &offset, const VkExtent3D &extent)
{
    return {image->storage->memory_offset + image_transfer_offset(image, layers, offset),
        image_plane_pitch(image), image->row_pitch, extent.width * VkDeviceSize{transfer_texel_bytes(image)},
        extent.height, transfer_plane_count(layers, extent)};
}


#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_layout_allocations_before_failure = -1;
extern "C" void osvgpu_vulkan_fixture_fail_layout_allocation_after(int count)
{
    fixture_layout_allocations_before_failure = count;
}
#endif

static osvgpu_submission_layout *submission_layout(osvgpu_submission &submission, VkImage image, uint32_t layer)
{
    layer = image_state_layer(image, layer);
    for (auto *entry = submission.layouts; entry; entry = entry->next)
        if (entry->image == image && entry->layer == layer) return entry;
#ifdef OSVGPU_WDDM_FIXTURE
    if (fixture_layout_allocations_before_failure == 0) return nullptr;
    if (fixture_layout_allocations_before_failure > 0) --fixture_layout_allocations_before_failure;
#endif
    auto *entry = static_cast<osvgpu_submission_layout *>(std::calloc(1, sizeof(osvgpu_submission_layout)));
    if (!entry) return nullptr;
    entry->image = image;
    entry->layer = layer;
    entry->layout = image_layer_layout(image, layer);
    if (image->mip_levels > 1)
        std::memcpy(entry->additional_mip_layouts, image->additional_mip_layouts,
            (image->mip_levels - 1) * sizeof(VkImageLayout));
    // Enqueue validates under sync_lock. A prior queued transition may still
    // be waiting on its semaphore, and will precede this entry on the queue.
    if (auto device = submission.timeline_queue_owner) {
        for (auto *prior = device->timeline_head; prior && prior != &submission;
             prior = prior->timeline_next) {
            for (auto *layout = prior->layouts; layout; layout = layout->next) {
                if (layout->image == image && layout->layer == layer) {
                    entry->layout = layout->layout;
                    if (image->mip_levels > 1)
                        std::memcpy(entry->additional_mip_layouts, layout->additional_mip_layouts,
                            (image->mip_levels - 1) * sizeof(VkImageLayout));
                    break;
                }
            }
        }
    }
    entry->next = submission.layouts;
    submission.layouts = entry;
    return entry;
}

static VkImageLayout &submission_mip_layout(osvgpu_submission_layout &planned, uint32_t mip)
{
    return mip ? planned.additional_mip_layouts[mip - 1] : planned.layout;
}

static bool transition_submission_levels(osvgpu_submission_layout &planned,
    const VkImageSubresourceRange &range, VkImageLayout old_layout, VkImageLayout new_layout)
{
    const uint32_t count = range.levelCount == VK_REMAINING_MIP_LEVELS ?
        planned.image->mip_levels - range.baseMipLevel : range.levelCount;
    for (uint32_t i = 0; i < count; ++i) {
        const auto layout = submission_mip_layout(planned, range.baseMipLevel + i);
        if (old_layout != VK_IMAGE_LAYOUT_UNDEFINED && layout != old_layout) return false;
    }
    for (uint32_t i = 0; i < count; ++i)
        submission_mip_layout(planned, range.baseMipLevel + i) = new_layout;
    return true;
}

// A barrier on a layered attachment moves every layer it names, each of which
// has its own planned layout; any other image has one for all its layers.
static VkResult transition_barrier_layers(osvgpu_submission &submission, VkImage image,
    const VkImageSubresourceRange &range, VkImageLayout old_layout, VkImageLayout new_layout)
{
    const uint32_t layers = !image->graphics_id ? 1 :
        range.layerCount == VK_REMAINING_ARRAY_LAYERS ? image->array_layers : range.layerCount;
    for (uint32_t layer = 0; layer < layers; ++layer) {
        auto *planned = submission_layout(submission, image, layer);
        if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
        if (!transition_submission_levels(*planned, range, old_layout, new_layout))
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    return VK_SUCCESS;
}

static void release_submission_layouts(osvgpu_submission &submission, bool retire)
{
    while (submission.layouts) {
        auto *entry = submission.layouts;
        submission.layouts = entry->next;
        if (retire) {
            image_layer_layout(entry->image, entry->layer) = entry->layout;
            if (entry->image->mip_levels > 1)
                std::memcpy(entry->image->additional_mip_layouts, entry->additional_mip_layouts,
                    (entry->image->mip_levels - 1) * sizeof(VkImageLayout));
        }
        std::free(entry);
    }
}

// The layout transitions of a vkCmdSetEvent2 or vkCmdWaitEvents2 dependency, by
// the rules of a barrier: the old layout is the tracked one or UNDEFINED, and
// equal layouts are no transition. The caller holds sync_lock.
static VkResult plan_dependency2_layouts(VkDevice device,
    osvgpu_submission &submission, const osvgpu_dependency2 &dependency)
{
    if (!dependency2_resources_live(device, dependency))
        return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < dependency.image_count; ++i) {
        const VkImageMemoryBarrier2 &barrier = dependency.images[i];
        if (barrier.oldLayout == barrier.newLayout) continue;
        const VkImageLayout before = canonical_layout(barrier.image, barrier.oldLayout);
        const VkResult moved = transition_barrier_layers(submission, barrier.image,
            barrier.subresourceRange, before, canonical_layout(barrier.image, barrier.newLayout));
        if (moved != VK_SUCCESS) return moved;
    }
    return VK_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_command_allocations_before_failure = -1;
extern "C" void osvgpu_vulkan_fixture_fail_command_allocation_after(int count)
{
    fixture_command_allocations_before_failure = count;
}
extern "C" uint32_t osvgpu_vulkan_fixture_pending_occurrences(VkCommandBuffer buffer)
{
    return buffer->pending_occurrences;
}
#ifdef OSVGPU_WDDM_FIXTURE
extern "C" bool osvgpu_vulkan_fixture_descriptor_buffer_layout(
    VkDescriptorSetLayout layout, const VkDeviceSize *sizes, VkDeviceSize *size,
    uint32_t binding, VkDeviceSize *offset)
{
    if (!size || !offset || !descriptor_buffer_layout_calculate(layout, sizes))
        return false;
    uint32_t i = 0;
    while (i < layout->binding_count && layout->bindings[i].binding != binding) ++i;
    if (i == layout->binding_count) return false;
    *size = layout->descriptor_buffer_size;
    *offset = layout->descriptor_buffer_binding_offsets[i];
    return true;
}
extern "C" size_t osvgpu_vulkan_fixture_sampler_descriptor_size(void)
{
    return static_cast<size_t>(osvgpu_sampler_descriptor_size);
}
extern "C" bool osvgpu_vulkan_fixture_encode_sampler_descriptor(
    VkDevice device, VkSampler sampler, void *destination, size_t capacity)
{
    return encode_sampler_descriptor(device, sampler, destination, capacity);
}
extern "C" bool osvgpu_vulkan_fixture_encode_descriptor(VkDevice device,
    VkDescriptorType type, VkSampler sampler, void *destination, size_t capacity)
{
    return encode_descriptor_fixture(device, type, sampler, destination, capacity);
}
#endif

extern "C" bool osvgpu_vulkan_fixture_fence_in_flight(VkFence fence)
{
    return fence->in_flight;
}
extern "C" bool osvgpu_vulkan_fixture_resource_live(VkDevice device,
    VkBuffer buffer, VkImage image, VkEvent event)
{
    bool buffer_live = !buffer;
    bool image_live = !image;
    bool event_live = !event;
    for (VkBuffer item = device->owned_buffers; item; item = item->next)
        if (item == buffer) buffer_live = item->live;
    for (VkImage item = device->images; item; item = item->next)
        if (item == image) image_live = item->live;
    for (VkEvent item = device->events; item; item = item->next)
        if (item == event) event_live = true;
    return buffer_live && image_live && event_live;
}
#endif

static VkResult reserve_command_occurrence(osvgpu_submission &submission, VkCommandBuffer buffer)
{
    if (buffer->pending_occurrences &&
        !(buffer->usage & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (buffer->pending_occurrences == UINT32_MAX) return VK_ERROR_OUT_OF_HOST_MEMORY;
#ifdef OSVGPU_WDDM_FIXTURE
    if (fixture_command_allocations_before_failure == 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (fixture_command_allocations_before_failure > 0)
        --fixture_command_allocations_before_failure;
#endif
    auto *entry = static_cast<osvgpu_submission_command *>(
        std::calloc(1, sizeof(osvgpu_submission_command)));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    entry->buffer = buffer;
    entry->next = submission.commands;
    submission.commands = entry;
    ++buffer->pending_occurrences;
    return VK_SUCCESS;
}

static void release_submission_commands(osvgpu_submission &submission, bool retire)
{
    while (submission.commands) {
        auto *entry = submission.commands;
        submission.commands = entry->next;
        VkCommandBuffer buffer = entry->buffer;
        --buffer->pending_occurrences;
        if (retire && (buffer->usage & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)) {
            buffer->submitted_once = true;
            buffer->state = osvgpu_command_state::invalid;
            if (buffer->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
                invalidate_secondary_dependents(buffer->owner, buffer);
        }
        std::free(entry);
    }
    while (submission.uniform_draws) {
        auto *entry = submission.uniform_draws;
        submission.uniform_draws = entry->next;
        std::free(entry);
    }
    while (submission.resources) {
        auto *entry = submission.resources;
        submission.resources = entry->next;
        if (entry->event) --static_cast<VkEvent>(entry->object)->pending_uses;
        else if (entry->image) --static_cast<VkImage>(entry->object)->pending_uses;
        else --static_cast<VkBuffer>(entry->object)->pending_uses;
        std::free(entry);
    }
    while (submission.dispatches) {
        auto *dispatch = submission.dispatches;
        submission.dispatches = dispatch->next;
        std::free(dispatch);
    }
    if (submission.fence) {
        if (retire) submission.fence->signaled = true;
        submission.fence->in_flight = false;
        submission.fence = VK_NULL_HANDLE;
    }
}

static VkResult pin_submission_buffer(osvgpu_submission &submission, VkBuffer buffer)
{
    if (!buffer) return VK_SUCCESS;
    if (buffer->destroying) return VK_ERROR_INITIALIZATION_FAILED;
    if (buffer->pending_uses == UINT32_MAX) return VK_ERROR_OUT_OF_HOST_MEMORY;
    auto *entry = static_cast<osvgpu_submission_resource *>(
        std::calloc(1, sizeof(osvgpu_submission_resource)));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    entry->object = buffer;
    entry->next = submission.resources;
    submission.resources = entry;
    ++buffer->pending_uses;
    return VK_SUCCESS;
}

static VkResult pin_submission_image(osvgpu_submission &submission, VkImage image)
{
#ifdef OSVGPU_GDI_PRESENT
    if (image && image->swapchain_owned && image->present_state != VkImage_T::swapchain_state::acquired)
        return VK_ERROR_INITIALIZATION_FAILED;
#endif
    if (!image) return VK_SUCCESS;
    if (image->destroying) return VK_ERROR_INITIALIZATION_FAILED;
    if (image->pending_uses == UINT32_MAX) return VK_ERROR_OUT_OF_HOST_MEMORY;
    auto *entry = static_cast<osvgpu_submission_resource *>(
        std::calloc(1, sizeof(osvgpu_submission_resource)));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    entry->object = image;
    entry->image = true;
    entry->next = submission.resources;
    submission.resources = entry;
    ++image->pending_uses;
    return VK_SUCCESS;
}

static VkResult pin_submission_event(osvgpu_submission &submission, VkEvent event)
{
    if (!event) return VK_SUCCESS;
    if (event->pending_uses == UINT32_MAX) return VK_ERROR_OUT_OF_HOST_MEMORY;
    auto *entry = static_cast<osvgpu_submission_resource *>(
        std::calloc(1, sizeof(osvgpu_submission_resource)));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    entry->object = event;
    entry->event = true;
    entry->next = submission.resources;
    submission.resources = entry;
    ++event->pending_uses;
    return VK_SUCCESS;
}

// A vkCmdSetEvent2 dependency names resources that no barrier node holds yet.
static VkResult pin_dependency2_resources(osvgpu_submission &submission,
    const osvgpu_dependency2 &dependency)
{
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; result == VK_SUCCESS && i < dependency.buffer_count; ++i)
        result = pin_submission_buffer(submission, dependency.buffers[i].buffer);
    for (uint32_t i = 0; result == VK_SUCCESS && i < dependency.image_count; ++i) {
        VkImage image = dependency.images[i].image;
        result = pin_submission_image(submission, image);
        if (result == VK_SUCCESS && image)
            result = pin_submission_buffer(submission, image->storage);
    }
    return result;
}

static VkResult pin_recorded_stream_resources(osvgpu_submission &submission,
    VkCommandBuffer buffer)
{
    for (auto *command = buffer->commands; command; command = command->next) {
        VkResult result = VK_SUCCESS;
        if (command->type == osvgpu_recorded_command_type::execute) {
            for (uint32_t i = 0; i < command->secondary_count; ++i) {
                result = pin_recorded_stream_resources(submission,
                    command->secondary_buffers[i]);
                if (result != VK_SUCCESS) return result;
            }
            continue;
        }
        switch (command->type) {
        case osvgpu_recorded_command_type::copy:
            result = pin_submission_buffer(submission, command->source);
            if (result == VK_SUCCESS) result = pin_submission_buffer(submission, command->destination);
            break;
        case osvgpu_recorded_command_type::draw:
            // Graphics validation resolves the attachment and pins its backing.
            break;
        case osvgpu_recorded_command_type::buffer_to_image:
        case osvgpu_recorded_command_type::image_to_buffer:
            result = pin_submission_buffer(submission, command->source ? command->source : command->destination);
            if (result == VK_SUCCESS) result = pin_submission_image(submission, command->image);
            if (result == VK_SUCCESS && command->image)
                result = pin_submission_buffer(submission, command->image->storage);
            break;
        case osvgpu_recorded_command_type::image_copy:
            result = pin_submission_image(submission, command->image);
            if (result == VK_SUCCESS) result = pin_submission_image(submission, command->image2);
            if (result == VK_SUCCESS && command->image)
                result = pin_submission_buffer(submission, command->image->storage);
            if (result == VK_SUCCESS && command->image2)
                result = pin_submission_buffer(submission, command->image2->storage);
            break;
        case osvgpu_recorded_command_type::image_blit:
            result = pin_submission_image(submission, command->image);
            if (result == VK_SUCCESS) result = pin_submission_image(submission, command->image2);
            if (result == VK_SUCCESS && command->image)
                result = pin_submission_buffer(submission, command->image->storage);
            if (result == VK_SUCCESS && command->image2)
                result = pin_submission_buffer(submission, command->image2->storage);
            break;
        case osvgpu_recorded_command_type::update:
        case osvgpu_recorded_command_type::fill:
        case osvgpu_recorded_command_type::copy_query_results:
        case osvgpu_recorded_command_type::buffer_marker:
            result = pin_submission_buffer(submission, command->destination);
            break;
        case osvgpu_recorded_command_type::clear_image:
            result = pin_submission_image(submission, command->image);
            if (result == VK_SUCCESS && command->image)
                result = pin_submission_buffer(submission, command->image->storage);
            break;
        case osvgpu_recorded_command_type::barrier:
            for (uint32_t i = 0; result == VK_SUCCESS && i < command->buffer_barrier_count; ++i)
                result = pin_submission_buffer(submission, command->buffer_barriers[i].buffer);
            for (uint32_t i = 0; result == VK_SUCCESS && i < command->image_barrier_count; ++i) {
                VkImage image = command->image_barriers[i].image;
                result = pin_submission_image(submission, image);
                if (result == VK_SUCCESS && image)
                    result = pin_submission_buffer(submission, image->storage);
            }
            break;
        case osvgpu_recorded_command_type::set_event:
        case osvgpu_recorded_command_type::reset_event:
            result = pin_submission_event(submission, command->event);
            if (result == VK_SUCCESS && command->dependency2)
                result = pin_dependency2_resources(submission, *command->dependency2);
            break;
        case osvgpu_recorded_command_type::wait_events:
            for (uint32_t i = 0; result == VK_SUCCESS && i < command->wait_event_count; ++i)
                result = pin_submission_event(submission, command->wait_events[i]);
            break;
        default:
            break;
        }
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}
// Called with sync_lock held. Keep execution outside the lock so callbacks and
// WDDM waits cannot run while semaphore state is locked. Batch staging is also
// delayed until its timeline waits are satisfied.
static void progress_timeline_queue(VkDevice device)
{
    // Host signals may enter while execution is outside sync_lock. One drainer
    // owns the FIFO until it either blocks on a wait or empties the queue.
    if (device->queue_busy) return;
    if (device->timeline_progressing) {
        device->timeline_progress_requested = true;
        return;
    }
    device->timeline_progressing = true;
    device->timeline_progress_requested = false;
    while (auto *entry = device->timeline_head) {
        if (device->lost) {
            retire_timeline_front(device, false);
            continue;
        }
        if (entry->timeline_cursor >= entry->inputs.initialized) {
            retire_timeline_front(device, true);
            continue;
        }
        const uint32_t i = entry->timeline_cursor;
        auto &batch = entry->inputs.batches[i];
        const auto *values = timeline_batch_values(*entry, i);
        bool ready = true;
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j) {
            VkSemaphore semaphore = batch.pWaitSemaphores[j];
            if (semaphore->timeline) {
                const uint64_t wait_value = values ? values->wait_values[j] : 0;
                if (read_timeline_value(semaphore) < wait_value) ready = false;
            } else if (!semaphore->signaled) ready = false;
        }
        if (!ready) {
            WakeAllConditionVariable(&device->sync_changed);
            return;
        }

        // Binary waits are consumed only when their FIFO batch becomes ready.
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
            if (!batch.pWaitSemaphores[j]->timeline)
                batch.pWaitSemaphores[j]->signaled = false;

        if (batch.commandBufferCount) {
            device->queue_busy = true;
            ReleaseSRWLockExclusive(&device->sync_lock);
            VkResult result = prepare_all_staged_commands(device, *entry, 1, &batch);
            if (result == VK_SUCCESS) {
                for (uint32_t j = 0; j < batch.commandBufferCount; ++j)
                    if (execute_command_stream(device, *entry, batch.pCommandBuffers[j]) != STATUS_SUCCESS) {
                        result = VK_ERROR_DEVICE_LOST;
                        break;
                    }
            }
            release_submission_staging(device, *entry);
            AcquireSRWLockExclusive(&device->sync_lock);
            device->queue_busy = false;
            if (result != VK_SUCCESS) device->lost = true;
        }
        if (device->lost) {
            WakeAllConditionVariable(&device->sync_changed);
            continue;
        }
        for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j) {
            VkSemaphore semaphore = batch.pSignalSemaphores[j];
            if (semaphore->timeline) {
                if (!publish_timeline_value(device, semaphore, values->signal_values[j])) {
                    device->lost = true;
                    break;
                }
            } else semaphore->signaled = true;
        }
        ++entry->timeline_cursor;
        WakeAllConditionVariable(&device->sync_changed);
    }
    WakeAllConditionVariable(&device->sync_changed);
}

// Caller enters with sync_lock held and owns timeline_progressing. Retain that
// ownership while callbacks and resource-list traversal run outside the lock.
static void finish_timeline_progress(VkDevice device)
{
    for (;;) {
        ReleaseSRWLockExclusive(&device->sync_lock);
#ifdef OSVGPU_WDDM_FIXTURE
        if (fixture_timeline_cleanup_entered && fixture_timeline_cleanup_release) {
            SetEvent(fixture_timeline_cleanup_entered);
            WaitForSingleObject(fixture_timeline_cleanup_release, INFINITE);
        }
#endif
        retry_pending_staging(device->transfer);
        retry_device_buffer_destroys(device);
        retry_device_image_destroys(device);
        retry_device_event_destroys(device);
        AcquireSRWLockExclusive(&device->sync_lock);
        if (device->timeline_progress_requested && !device->queue_busy) {
            device->timeline_progress_requested = false;
            // Hand ownership directly back to the existing drainer while the
            // lock is held; no competing signal can acquire it in this gap.
            device->timeline_progressing = false;
            progress_timeline_queue(device);
            continue;
        }
        device->timeline_progressing = false;
        WakeAllConditionVariable(&device->sync_changed);
        return;
    }
}

#ifndef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
static DWORD WINAPI timeline_worker_main(void *argument)
{
    auto device = static_cast<VkDevice>(argument);
    AcquireSRWLockExclusive(&device->sync_lock);
    while (!device->timeline_worker_stop) {
        while (!device->timeline_worker_stop && !device->timeline_progress_requested) {
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
            // A foreign device can advance a shared fence without a host
            // Vulkan call. Recheck a stalled head without occupying a GPU queue.
            const DWORD timeout = device->external_semaphore_win32_enabled && device->timeline_head ? 2 : INFINITE;
            if (!SleepConditionVariableSRW(&device->sync_changed, &device->sync_lock, timeout, 0) &&
                GetLastError() == ERROR_TIMEOUT)
                break;
#else
            SleepConditionVariableSRW(&device->sync_changed, &device->sync_lock, INFINITE, 0);
#endif
        }
        if (device->timeline_worker_stop) break;
        progress_timeline_queue(device);
        if (device->timeline_progressing) finish_timeline_progress(device);
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return 0;
}
#endif

#include "vulkan/spirv_uniform.inc"
#include "vulkan/spirv_push_constants.inc"
#include "vulkan/spirv_resources.inc"

#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
// Validate the input descriptor against this draw's framebuffer attachment.
static VkResult pin_graphics_input(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &draw, const VkRecordedCommand *bind)
{
    if (!bind || bind->first_set || bind->descriptor_set_count != 1 ||
        bind->dynamic_offset_count) return VK_ERROR_INITIALIZATION_FAILED;
    const auto layout = find_pipeline_layout(device, bind->pipeline_layout);
    const auto set = find_device_descriptor_set(device, bind->descriptor_sets[0]);
    osvgpu_pipeline_set_layout expected{};
    expected.binding_count = draw.pipeline->input_binding_count;
    expected.bindings = draw.pipeline->input_bindings;
    if (!layout || layout->generation != bind->descriptor_layout_generation ||
        !set || set->generation != bind->descriptor_set_generations[0] ||
        !descriptor_set_layout_compatible(expected, set) || set->layout_flags)
        return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
        if (!(draw.draw_input_mask & (1u << slot))) continue;
        const auto &input = draw.draw_inputs[slot];
        uint64_t index = 0;
        if (!descriptor_payload_index(set, draw.pipeline->input_descriptor_bindings[slot], 0, index) ||
            index >= set->payload_count) return VK_ERROR_INITIALIZATION_FAILED;
        const auto &descriptor = set->payloads[index].image;
        const auto expected_image = find_graphics_image(device, draw, false, input.image);
        const auto view = find_live_image_view(device, descriptor.imageView);
        if (!view || !expected_image || view->image != expected_image ||
            view->format != VK_FORMAT_R8G8B8A8_UNORM ||
            view->range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
            view->range.baseArrayLayer != input.base_layer ||
            view->range.layerCount != input.layer_count ||
            !(view->image->usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) ||
            descriptor.imageLayout != input.layout)
            return VK_ERROR_INITIALIZATION_FAILED;
        const VkResult pin = pin_submission_image(submission, expected_image);
        if (pin != VK_SUCCESS) return pin;
        const uint32_t mask = draw.draw_view_mask ? draw.draw_view_mask : 1u;
        for (uint32_t view_index = 0; view_index < view->range.layerCount; ++view_index) {
            if (!(mask & (1u << view_index))) continue;
            const uint32_t layer = view->range.baseArrayLayer + view_index;
            const VkBuffer storage = image_layer_storage(expected_image, layer);
            if (!storage || !storage->allocation) return VK_ERROR_INITIALIZATION_FAILED;
            const auto *planned = submission_layout(submission, expected_image, layer);
            if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
            if (planned->layout != input.layout) return VK_ERROR_INITIALIZATION_FAILED;
            const VkResult buffer_pin = pin_submission_buffer(submission, storage);
            if (buffer_pin != VK_SUCCESS) return buffer_pin;
        }
    }
    return VK_SUCCESS;
}
#endif

// Caller holds sync_lock. Match the recorded IDs before using the handles.
static bool live_resolve_binding(VkDevice device, VkImage handle, uint64_t id)
{
    for (VkImage image = device->images; image; image = image->next) {
        if (image != handle || image->graphics_id != id) continue;
        const VkBuffer storage = image->storage;
        return image->live && !image->destroy_requested && !image->destroying &&
            image->memory && !image->memory->freed && storage && storage->live &&
            !storage->destroy_requested && !storage->destroying && storage->allocation &&
            storage->memory == image->memory;
    }
    return false;
}

// Caller holds sync_lock. A transfer image destination, named by its serial.
static bool live_staged_resolve_destination(VkDevice device, VkImage handle, uint64_t serial)
{
    for (VkImage image = device->images; image; image = image->next) {
        if (image != handle || image->serial != serial || image->graphics_id) continue;
        const VkBuffer storage = image->storage;
        return image->live && !image->destroy_requested && !image->destroying &&
            image->memory && !image->memory->freed && storage && storage->live &&
            !storage->destroy_requested && !storage->destroying && storage->allocation &&
            storage->memory == image->memory;
    }
    return false;
}

static VkResult validate_image_resolve(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    const VkImage source = command.image, destination = command.image2;
    if (!graphics_enabled(device) || !transfer_calls().render || !transfer_calls().signal ||
        !live_resolve_binding(device, source, command.resolve_source_id) ||
        !(command.resolve_staged ?
            live_staged_resolve_destination(device, destination, command.resolve_destination_id) :
            live_resolve_binding(device, destination, command.resolve_destination_id)))
        return VK_ERROR_INITIALIZATION_FAILED;

#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    if (command.d16_resolve) {
        const auto &box = command.draw_state.scissor;
        const VkFormat format = command.d24s8_resolve ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D16_UNORM;
        const uint32_t bytes_per_pixel = command.d24s8_resolve ? 16 : 8;
        if (!device->transfer->backend.d16_msaa4 ||
            (command.d24s8_resolve && !device->transfer->backend.d24s8) ||
            source->format != format || destination->format != format ||
            source->samples != VK_SAMPLE_COUNT_4_BIT ||
            destination->samples != VK_SAMPLE_COUNT_1_BIT || source->memory == destination->memory ||
            !(source->usage & destination->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ||
            box[0] < 0 || box[1] < 0 || box[0] >= box[2] || box[1] >= box[3] ||
            uint32_t(box[2]) > std::min(source->extent.width, destination->extent.width) ||
            uint32_t(box[3]) > std::min(source->extent.height, destination->extent.height) ||
            command.size != VkDeviceSize{bytes_per_pixel} * (box[2] - box[0]) * (box[3] - box[1]))
            return VK_ERROR_INITIALIZATION_FAILED;
        auto *src_layout = submission_layout(submission, source);
        auto *dst_layout = submission_layout(submission, destination);
        if (!src_layout || !dst_layout) return VK_ERROR_OUT_OF_HOST_MEMORY;
        if (src_layout->layout != command.image_layout ||
            (command.draw_old_layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                dst_layout->layout != command.draw_old_layout))
            return VK_ERROR_INITIALIZATION_FAILED;
        dst_layout->layout = command.image_layout2;
        VkResult result = pin_submission_image(submission, source);
        if (result == VK_SUCCESS) result = pin_submission_image(submission, destination);
        if (result == VK_SUCCESS) result = pin_submission_buffer(submission, source->storage);
        if (result == VK_SUCCESS) result = pin_submission_buffer(submission, destination->storage);
        return result;
    }
#endif
    const auto source_desc = rgba8_4x_attachment_desc({source->extent.width, source->extent.height});
    const auto destination_desc = osvgpu_wddm_rgba8_attachment_layout(
        destination->extent.width, destination->extent.height);
    if (!source_desc.allocation_bytes || source->size != source_desc.allocation_bytes ||
        source->row_pitch != source_desc.pitch || !destination_desc.bytes ||
        (!command.resolve_staged && (destination->size != destination_desc.bytes ||
            destination->row_pitch != destination_desc.pitch)) ||
        (command.resolve_staged && (!destination->memory->backing ||
            command.size != destination_desc.bytes)) ||
        source->storage->allocation == destination->storage->allocation)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (source->memory == destination->memory) {
        const VkDeviceSize src = source->storage->memory_offset;
        const VkDeviceSize dst = destination->storage->memory_offset;
        if (src < dst + destination->size && dst < src + source->size)
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto *source_plan = submission_layout(submission, source);
    auto *destination_plan = submission_layout(submission, destination);
    if (!source_plan || !destination_plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (source_plan->layout != command.image_layout)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (command.resolve_subpass) {
        // The render pass moves the resolve attachment between its layouts.
        if (command.draw_old_layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                destination_plan->layout != command.draw_old_layout)
            return VK_ERROR_INITIALIZATION_FAILED;
        destination_plan->layout = command.image_layout2;
    } else if (destination_plan->layout != command.image_layout2) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    VkResult result = pin_submission_image(submission, source);
    if (result == VK_SUCCESS) result = pin_submission_image(submission, destination);
    if (result == VK_SUCCESS) result = pin_submission_buffer(submission, source->storage);
    if (result == VK_SUCCESS) result = pin_submission_buffer(submission, destination->storage);
    return result;
}

// The caller holds sync_lock while resolving descriptors and pinning their backing.
// "pass" is the primary's execute record when "buffer" continues its render
// pass, else null.
static VkResult validate_recorded_stream(VkDevice device, osvgpu_submission &submission,
    VkCommandBuffer buffer, const VkRecordedCommand *pass)
{
    const VkResult reservation = reserve_command_occurrence(submission, buffer);
    if (reservation != VK_SUCCESS) return reservation;
    // There is no graphics backend: never complete a render scope without it.
    if (buffer->draw_state && buffer->draw_state->render_work
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        && !buffer->draw_state->live_render_work
#endif
    ) return VK_ERROR_INITIALIZATION_FAILED;
    const VkRecordedCommand *uniform_bind = nullptr;
    osvgpu_graphics_push_state push{};
    for (VkRecordedCommand *command = buffer->commands; command; command = command->next) {
        if (command->type == osvgpu_recorded_command_type::push_constants &&
            device->transfer->backend.spirv_graphics_uniform) {
            apply_graphics_push(push, *command);
            continue;
        }
        if ((command->type == osvgpu_recorded_command_type::bind_descriptor_sets &&
             !descriptor_dependencies_live(device, *command)) ||
            (command->type == osvgpu_recorded_command_type::push_descriptor_set &&
             !push_descriptor_dependencies_live(device, *command)))
            return VK_ERROR_INITIALIZATION_FAILED;
        if ((command->type == osvgpu_recorded_command_type::bind_descriptor_sets ||
                command->type == osvgpu_recorded_command_type::push_descriptor_set) &&
            command->bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS &&
            device->transfer->backend.spirv_graphics_uniform) {
            if (record_supplies_set_zero(*command)) uniform_bind = command;
            continue;
        }
        if (command->type == osvgpu_recorded_command_type::bind_pipeline &&
            command->bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
            if (!graphics_enabled(device) || !command->pipeline ||
                command->pipeline->destroy_requested) return VK_ERROR_INITIALIZATION_FAILED;
            continue;
        }
        if (is_transfer_record(command->type) &&
                !transfer_objects_unchanged(device, *command))
            return VK_ERROR_INITIALIZATION_FAILED;
        if (command->type == osvgpu_recorded_command_type::execute) {
            if (!command->secondary_count || !command->secondary_buffers) return VK_ERROR_INITIALIZATION_FAILED;
            for (uint32_t i = 0; i < command->secondary_count; ++i) {
                VkCommandBuffer secondary = command->secondary_buffers[i];
                if (!secondary || !secondary->live || secondary->owner != device ||
                    !secondary->pool || !secondary->pool->live ||
                    secondary->level != VK_COMMAND_BUFFER_LEVEL_SECONDARY ||
                    secondary->state != osvgpu_command_state::executable ||
                    (secondary->usage & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT &&
                        secondary->submitted_once)) return VK_ERROR_INITIALIZATION_FAILED;
                const bool continues = command->draw_framebuffer_id != 0;
                if (secondary->graphics_inherit.active != continues)
                    return VK_ERROR_INITIALIZATION_FAILED;
                const VkResult result = validate_recorded_stream(device, submission, secondary,
                    continues ? command : nullptr);
                if (result != VK_SUCCESS) return result;
            }
            uniform_bind = nullptr;
            push = {};
            continue;
        }
        if (command->deferred) {
            const VkResult reads = pin_deferred_reads(device, submission, *command);
            if (reads != VK_SUCCESS) return reads;
        }
        if (command->type == osvgpu_recorded_command_type::conditional_begin ||
            command->type == osvgpu_recorded_command_type::conditional_end) continue;
        if (compute_enabled(device) &&
            (command->type == osvgpu_recorded_command_type::bind_descriptor_sets ||
                command->type == osvgpu_recorded_command_type::push_descriptor_set) &&
            command->bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) continue;
        if (compute_enabled(device) &&
            command->type == osvgpu_recorded_command_type::bind_pipeline &&
            command->bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) {
            if (!command->pipeline || command->pipeline->destroy_requested)
                return VK_ERROR_INITIALIZATION_FAILED;
            continue;
        }
        if (compute_enabled(device) && command->type == osvgpu_recorded_command_type::dispatch) {
            const VkResult result = plan_compute_dispatch(device, submission, *command);
            if (result != VK_SUCCESS) return result;
            continue;
        }
        auto valid_destination = [device](VkBuffer destination) {
            return destination && destination->owner == device && destination->live &&
                !destination->destroy_requested && destination->memory &&
                !destination->memory->freed && destination->allocation &&
                (destination->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        };
        if (command->type == osvgpu_recorded_command_type::draw) {
            const VkRecordedCommand placed = pass ?
                inherited_draw(*command, *pass) : VkRecordedCommand{};
            const VkRecordedCommand &target = pass ? placed : *command;
            VkImage image = find_graphics_image(device, target);
            VkImage depth = target.draw_depth_id ? find_graphics_image(device, target, true) : nullptr;
            if (target.draw_depth_id && (!depth || !depth->storage || !depth->storage->allocation ||
                    !depth->memory || depth->memory->freed))
                return VK_ERROR_INITIALIZATION_FAILED;
            if (depth && image && depth->memory == image->memory) {
                const auto depth_offset = depth->storage->memory_offset;
                const auto color_offset = image->storage ? image->storage->memory_offset : 0;
                if (depth_offset < color_offset + image->size && color_offset < depth_offset + depth->size)
                    return VK_ERROR_INITIALIZATION_FAILED;
            }
            VkBuffer vertex = command->source;
            VkBuffer index = command->draw_indices;
            if (!graphics_enabled(device) || !image || !image->storage ||
                !image->storage->allocation || !image->memory || image->memory->freed ||
                (command->pipeline && (command->pipeline->destroy_requested ||
                    (command->pipeline->draw_packet.vertex_inputs && (!vertex || !vertex->live ||
                        !vertex->allocation || !vertex->memory || vertex->memory->freed)))))
                return VK_ERROR_INITIALIZATION_FAILED;
            if (index && (!index->live || index->destroy_requested || !index->allocation ||
                !index->memory || index->memory->freed))
                return VK_ERROR_INITIALIZATION_FAILED;
            VkResult pin = pin_submission_image(submission, image);
            const uint32_t mask = target.draw_view_mask ? target.draw_view_mask : 1;
            for (uint32_t view = 0; pin == VK_SUCCESS && view < osvgpu_color_attachment_layers; ++view) {
                if (!(mask & (1u << view))) continue;
                const auto storage = image_layer_storage(image, target.draw_base_layer + view);
                if (!storage || !storage->allocation) return VK_ERROR_INITIALIZATION_FAILED;
                pin = pin_submission_buffer(submission, storage);
            }
            if (pin == VK_SUCCESS && depth) pin = pin_submission_image(submission, depth);
            for (uint32_t view = 0; pin == VK_SUCCESS && depth && view < osvgpu_color_attachment_layers; ++view) {
                if (!(mask & (1u << view))) continue;
                const auto storage = image_layer_storage(depth, target.draw_depth_base_layer + view);
                if (!storage || !storage->allocation) return VK_ERROR_INITIALIZATION_FAILED;
                pin = pin_submission_buffer(submission, storage);
            }
            if (pin == VK_SUCCESS && vertex) pin = pin_submission_buffer(submission, vertex);
            if (pin == VK_SUCCESS && index) pin = pin_submission_buffer(submission, index);
            if (pin != VK_SUCCESS) return pin;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            for (uint32_t slot = 1; slot < target.draw_color_count; ++slot) {
                const auto output = find_graphics_image(device, target, false, target.draw_extra_colors[slot - 1]);
                if (!output || !output->memory || output->memory->freed ||
                    output->extent.width != image->extent.width || output->extent.height != image->extent.height ||
                    output->row_pitch != image->row_pitch) return VK_ERROR_INITIALIZATION_FAILED;
                pin = pin_submission_image(submission, output);
                if (pin != VK_SUCCESS) return pin;
                for (uint32_t view = 0; view < osvgpu_color_attachment_layers; ++view) {
                    if (!(mask & (1u << view))) continue;
                    const uint32_t layer = target.draw_extra_base_layers[slot - 1] + view;
                    const auto storage = image_layer_storage(output, layer);
                    if (!storage || !storage->allocation) return VK_ERROR_INITIALIZATION_FAILED;
                    const auto *planned = submission_layout(submission, output, layer);
                    if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
                    if (planned->layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
                        return VK_ERROR_INITIALIZATION_FAILED;
                    pin = pin_submission_buffer(submission, storage);
                    if (pin != VK_SUCCESS) return pin;
                }
            }
            if (target.draw_input_mask) {
                pin = pin_graphics_input(device, submission, target, uniform_bind);
                if (pin != VK_SUCCESS) return pin;
            }
#endif
            if (command->pipeline) {
                pin = resolve_graphics_resources(device, submission, *command, uniform_bind, push);
                if (pin != VK_SUCCESS) return pin;
            }
            if (depth && (command->draw_depth_layout || !command->draw_layout_transition)) {
                for (uint32_t view = 0; view < osvgpu_color_attachment_layers; ++view) {
                    if (!(mask & (1u << view))) continue;
                    auto *planned_depth = submission_layout(submission, depth,
                        target.draw_depth_base_layer + view);
                    if (!planned_depth) return VK_ERROR_OUT_OF_HOST_MEMORY;
                    const auto required = command->draw_depth_layout ? command->draw_old_layout : target.draw_depth_reference_layout;
                    if (required != VK_IMAGE_LAYOUT_UNDEFINED && planned_depth->layout != required)
                        return VK_ERROR_INITIALIZATION_FAILED;
                    if (command->draw_depth_layout) planned_depth->layout = command->draw_new_layout;
                }
                if (command->draw_depth_layout) continue;
                if (d16_depth_read_only(target.draw_depth_reference_layout) &&
                    (command->draw_depth_write || command->draw_depth_clear))
                    return VK_ERROR_INITIALIZATION_FAILED;
            }
            for (uint32_t view = 0; view < osvgpu_color_attachment_layers; ++view) {
                if (!(mask & (1u << view))) continue;
                auto *planned = submission_layout(submission, image, target.draw_base_layer + view);
                if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
                if (command->draw_layout_transition) {
                    if (command->draw_old_layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                        planned->layout != command->draw_old_layout)
                        return VK_ERROR_INITIALIZATION_FAILED;
                    planned->layout = command->draw_new_layout;
                } else if (attachment_work_enabled(device)) {
                    const auto required =
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
                        target.draw_color_reference_layout != VK_IMAGE_LAYOUT_UNDEFINED ?
                            target.draw_color_reference_layout :
#endif
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    if (planned->layout != required) return VK_ERROR_INITIALIZATION_FAILED;
                } else {
                    planned->layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                }
            }
        } else if (command->type == osvgpu_recorded_command_type::copy) {
            auto *source = command->source;
            auto *destination = command->destination;
            if (!source || !destination || !source->live || !destination->live ||
                source->owner != device || destination->owner != device ||
                source->destroy_requested || destination->destroy_requested ||
                !source->memory || !destination->memory || source->memory->freed ||
                destination->memory->freed || !source->allocation ||
                !destination->allocation) return VK_ERROR_INITIALIZATION_FAILED;
            if (copy_backing_ranges_overlap(source, destination,
                    command->region_count, command->regions))
                return VK_ERROR_INITIALIZATION_FAILED;
        } else if (command->type == osvgpu_recorded_command_type::update ||
            command->type == osvgpu_recorded_command_type::fill) {
            if (!valid_destination(command->destination) ||
                command->offset > command->destination->size ||
                command->size > command->destination->size - command->offset ||
                (command->type == osvgpu_recorded_command_type::update &&
                    (!command->payload || !command->size))) return VK_ERROR_INITIALIZATION_FAILED;
        } else if (command->type == osvgpu_recorded_command_type::buffer_to_image ||
            command->type == osvgpu_recorded_command_type::image_to_buffer) {
            VkImage image = command->image;
            VkBuffer buffer_resource = command->type ==
                osvgpu_recorded_command_type::buffer_to_image ? command->source :
                    command->destination;
            if (!image || image->owner != device || !image->live || !image->storage ||
                !image->storage->live || image->storage->destroy_requested ||
                !image->storage->allocation || !image->memory || image->memory->freed ||
                !buffer_resource || buffer_resource->owner != device ||
                !buffer_resource->live || buffer_resource->destroy_requested ||
                !buffer_resource->memory || buffer_resource->memory->freed ||
                !buffer_resource->allocation) return VK_ERROR_INITIALIZATION_FAILED;
            if ((command->type == osvgpu_recorded_command_type::buffer_to_image &&
                    (command->image_layout != VK_IMAGE_LAYOUT_GENERAL &&
                        command->image_layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)) ||
                (command->type == osvgpu_recorded_command_type::image_to_buffer &&
                    (command->image_layout != VK_IMAGE_LAYOUT_GENERAL &&
                        command->image_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)))
                return VK_ERROR_INITIALIZATION_FAILED;
            for (uint32_t i = 0; i < command->region_count; ++i) {
                const auto &region = command->image_regions[i];
                if (!valid_buffer_image_region(buffer_resource, image, region))
                    return VK_ERROR_INITIALIZATION_FAILED;
                const uint32_t layer = region.imageSubresource.baseArrayLayer;
                const VkBuffer storage = image_layer_storage(image, layer);
                if (!storage || !storage->allocation) return VK_ERROR_INITIALIZATION_FAILED;
                auto *planned = submission_layout(submission, image, layer);
                if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
                if (submission_mip_layout(*planned, region.imageSubresource.mipLevel) !=
                        command->image_layout) return VK_ERROR_INITIALIZATION_FAILED;
                const VkResult pin = pin_submission_buffer(submission, storage);
                if (pin != VK_SUCCESS) return pin;
            }
            if (buffer_resource->memory == image->memory && image->optimal_color_layout.count &&
                storage_ranges_overlap(buffer_resource, image->storage))
                return VK_ERROR_INITIALIZATION_FAILED;
            if (buffer_resource->memory == image->memory && !image->optimal_color_layout.count) {
                const VkDeviceSize texel_bytes = transfer_texel_bytes(image);
                for (uint32_t i = 0; i < command->region_count; ++i) {
                    const auto &buffer_region = command->image_regions[i];
                    const VkDeviceSize buffer_base = buffer_resource->memory_offset +
                        buffer_region.bufferOffset;
                    const VkDeviceSize row_pitch = texel_bytes * (buffer_region.bufferRowLength ?
                        buffer_region.bufferRowLength : buffer_region.imageExtent.width);
                    for (uint32_t j = 0; j < command->region_count; ++j) {
                        const auto &image_region = command->image_regions[j];
                        if (image->graphics_id) {
                            const auto storage = image_layer_storage(image, image_region.imageSubresource.baseArrayLayer);
                        const VkDeviceSize image_base = storage->memory_offset +
                            static_cast<VkDeviceSize>(image_region.imageOffset.y) * image->row_pitch +
                            static_cast<VkDeviceSize>(image_region.imageOffset.x) * texel_bytes;
                        if (!image_rows_disjoint(buffer_base, row_pitch, image_base, image->row_pitch,
                                buffer_region.imageExtent.width * texel_bytes,
                                buffer_region.imageExtent.height, image_region.imageExtent.width * texel_bytes,
                                image_region.imageExtent.height)) return VK_ERROR_INITIALIZATION_FAILED;
                            continue;
                        }
                        const VkDeviceSize buffer_height = buffer_region.bufferImageHeight ?
                            buffer_region.bufferImageHeight : buffer_region.imageExtent.height;
                        const uint32_t planes = transfer_plane_count(buffer_region.imageSubresource,
                            buffer_region.imageExtent);
                        const transfer_plane_rows buffer_rows{buffer_base,
                            planes > 1 ? row_pitch * buffer_height : 0, row_pitch,
                            buffer_region.imageExtent.width * texel_bytes,
                            buffer_region.imageExtent.height, planes};
                        if (!transfer_plane_rows_disjoint(buffer_rows, image_transfer_rows(image,
                                image_region.imageSubresource, image_region.imageOffset,
                                image_region.imageExtent))) return VK_ERROR_INITIALIZATION_FAILED;
                    }
                }
            }
        } else if (command->type == osvgpu_recorded_command_type::image_resolve) {
            const VkResult result = validate_image_resolve(device, submission, *command);
            if (result != VK_SUCCESS) return result;
        } else if (command->type == osvgpu_recorded_command_type::image_copy) {
            VkImage source = command->image;
            VkImage destination = command->image2;
            auto *source_plan = source && source->owner == device && source->live ?
                submission_layout(submission, source) : nullptr;
            auto *destination_plan = destination && destination->owner == device && destination->live ?
                submission_layout(submission, destination) : nullptr;
            if ((source && source->owner == device && source->live && !source_plan) ||
                (destination && destination->owner == device && destination->live && !destination_plan))
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            if (!source || !destination || source->owner != device ||
                destination->owner != device || !source->live || !destination->live ||
                !source->storage || !destination->storage ||
                source->storage->destroy_requested || destination->storage->destroy_requested ||
                !source->storage->allocation || !destination->storage->allocation ||
                !source->memory || !destination->memory ||
                source->memory->freed || destination->memory->freed ||
                !source_plan || !destination_plan ||
                source_plan->layout != command->image_layout ||
                destination_plan->layout != command->image_layout2 ||
                (command->image_layout != VK_IMAGE_LAYOUT_GENERAL &&
                    command->image_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
                (command->image_layout2 != VK_IMAGE_LAYOUT_GENERAL &&
                    command->image_layout2 != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL))
                return VK_ERROR_INITIALIZATION_FAILED;
            for (uint32_t i = 0; i < command->region_count; ++i) {
                const auto &region = command->image_copy_regions[i];
                if (!valid_image_copy_region(source, destination, region) ||
                    submission_mip_layout(*source_plan, region.srcSubresource.mipLevel) != command->image_layout ||
                    submission_mip_layout(*destination_plan, region.dstSubresource.mipLevel) != command->image_layout2)
                    return VK_ERROR_INITIALIZATION_FAILED;
            }
            const bool optimal = source->optimal_color_layout.count || destination->optimal_color_layout.count;
            if (optimal && source != destination && source->memory == destination->memory &&
                storage_ranges_overlap(source->storage, destination->storage))
                return VK_ERROR_INITIALIZATION_FAILED;
            if (!optimal && source->memory == destination->memory) {
                for (uint32_t i = 0; i < command->region_count; ++i) {
                  const auto &src = command->image_copy_regions[i];
                  for (uint32_t j = 0; j < command->region_count; ++j) {
                    const auto &dst = command->image_copy_regions[j];
                    if (!transfer_plane_rows_disjoint(
                            image_transfer_rows(source, src.srcSubresource, src.srcOffset, src.extent),
                            image_transfer_rows(destination, dst.dstSubresource, dst.dstOffset, dst.extent)))
                        return VK_ERROR_INITIALIZATION_FAILED;
                  }
                }
            }
        } else if (command->type == osvgpu_recorded_command_type::clear_image) {
            VkImage image = command->image;
            auto *plan = image && image->owner == device && image->live ? submission_layout(submission, image) : nullptr;
            if (image && image->owner == device && image->live && !plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
            if (!image || image->owner != device || !image->live ||
                !transfer_texel_bytes(image) || linear_graphics_attachment(image) ||
                (image->type != VK_IMAGE_TYPE_1D && image->type != VK_IMAGE_TYPE_2D) ||
                !image->storage || !image->storage->live || image->storage->destroy_requested ||
                !image->storage->allocation || !image->memory || image->memory->freed || !plan ||
                plan->layout != command->image_layout ||
                (command->image_layout != VK_IMAGE_LAYOUT_GENERAL && command->image_layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) ||
                !(image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !command->payload || !command->region_count ||
                command->size != static_cast<VkDeviceSize>(image->extent.width) *
                    image->extent.height * transfer_texel_bytes(image))
                return VK_ERROR_INITIALIZATION_FAILED;
            for (uint32_t i = 0; i < command->region_count; ++i) {
                const auto &range = static_cast<const VkImageSubresourceRange *>(command->payload)[i];
                if (range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || range.baseMipLevel != 0 ||
                    range.levelCount != 1 || range.baseArrayLayer != 0 || range.layerCount != 1)
                    return VK_ERROR_INITIALIZATION_FAILED;
            }
        } else if (command->type == osvgpu_recorded_command_type::clear_depth_image) {
            const VkResult result = validate_depth_image_clear(device, submission, *command);
            if (result != VK_SUCCESS) return result;
        } else if (command->type == osvgpu_recorded_command_type::upload_d16 ||
            command->type == osvgpu_recorded_command_type::readback_d16) {
            const VkResult result = validate_d16_transfer(device, submission, *command);
            if (result != VK_SUCCESS) return result;
        } else if (command->type == osvgpu_recorded_command_type::image_blit) {
            VkImage source = command->image, destination = command->image2;
            auto *source_plan = source && source->owner == device && source->live ? submission_layout(submission, source) : nullptr;
            auto *destination_plan = destination && destination->owner == device && destination->live ? submission_layout(submission, destination) : nullptr;
            if ((source && source->owner == device && source->live && !source_plan) || (destination && destination->owner == device && destination->live && !destination_plan)) return VK_ERROR_OUT_OF_HOST_MEMORY;
            if (!source || !destination || source->owner != device || destination->owner != device || !source->live || !destination->live ||
                !source->storage || !destination->storage || source->storage->destroy_requested || destination->storage->destroy_requested ||
                !source->storage->allocation || !destination->storage->allocation || !source->memory || !destination->memory ||
                source->memory->freed || destination->memory->freed || !source_plan || !destination_plan ||
                (command->image_layout != VK_IMAGE_LAYOUT_GENERAL && command->image_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
                (command->image_layout2 != VK_IMAGE_LAYOUT_GENERAL && command->image_layout2 != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)) return VK_ERROR_INITIALIZATION_FAILED;
            for (uint32_t i = 0; i < command->region_count; ++i) {
                const auto &region = command->image_blit_regions[i];
                if (!valid_image_blit_region(source, destination, region) ||
                    submission_mip_layout(*source_plan, region.srcSubresource.mipLevel) != command->image_layout ||
                    submission_mip_layout(*destination_plan, region.dstSubresource.mipLevel) != command->image_layout2)
                    return VK_ERROR_INITIALIZATION_FAILED;
            }
            const bool optimal = source->optimal_color_layout.count || destination->optimal_color_layout.count;
            if (optimal && source != destination && source->memory == destination->memory &&
                storage_ranges_overlap(source->storage, destination->storage))
                return VK_ERROR_INITIALIZATION_FAILED;
            if (!optimal && source->memory == destination->memory) {
                for (uint32_t i=0; i<command->region_count; ++i) for (uint32_t j=0; j<command->region_count; ++j) {
                    const auto &src=command->image_blit_regions[i]; const auto &dst=command->image_blit_regions[j];
                    const int32_t sx0=src.srcOffsets[0].x<src.srcOffsets[1].x?src.srcOffsets[0].x:src.srcOffsets[1].x, sx1=src.srcOffsets[0].x>src.srcOffsets[1].x?src.srcOffsets[0].x:src.srcOffsets[1].x;
                    const int32_t sy0=src.srcOffsets[0].y<src.srcOffsets[1].y?src.srcOffsets[0].y:src.srcOffsets[1].y, sy1=src.srcOffsets[0].y>src.srcOffsets[1].y?src.srcOffsets[0].y:src.srcOffsets[1].y;
                    const int32_t dx0=dst.dstOffsets[0].x<dst.dstOffsets[1].x?dst.dstOffsets[0].x:dst.dstOffsets[1].x, dx1=dst.dstOffsets[0].x>dst.dstOffsets[1].x?dst.dstOffsets[0].x:dst.dstOffsets[1].x;
                    const int32_t dy0=dst.dstOffsets[0].y<dst.dstOffsets[1].y?dst.dstOffsets[0].y:dst.dstOffsets[1].y, dy1=dst.dstOffsets[0].y>dst.dstOffsets[1].y?dst.dstOffsets[0].y:dst.dstOffsets[1].y;
                    const VkDeviceSize st=transfer_texel_bytes(source), dt=transfer_texel_bytes(destination);
                    const VkDeviceSize sb=source->storage->memory_offset+static_cast<VkDeviceSize>(sy0)*source->row_pitch+sx0*st;
                    const VkDeviceSize db=destination->storage->memory_offset+static_cast<VkDeviceSize>(dy0)*destination->row_pitch+dx0*dt;
                    if (sx1 == sx0 || sy1 == sy0 || dx1 == dx0 || dy1 == dy0) continue; // empty boxes cannot overlap
                    if (!image_rows_disjoint(sb, source->row_pitch, db, destination->row_pitch, (sx1-sx0)*st, sy1-sy0, (dx1-dx0)*dt, dy1-dy0)) return VK_ERROR_INITIALIZATION_FAILED;
                }
            }
        } else if (command->type == osvgpu_recorded_command_type::barrier ||
            command->type == osvgpu_recorded_command_type::wait_events) {
            if (command->type == osvgpu_recorded_command_type::wait_events &&
                graphics_enabled(device)) {
                const VkResult waits = validate_event_command(device, submission, *command);
                if (waits != VK_SUCCESS) return waits;
            } else if (command->type == osvgpu_recorded_command_type::wait_events) {
                if (!command->wait_event_count || !command->wait_events ||
                    command->src_stage != VK_PIPELINE_STAGE_TRANSFER_BIT ||
                    command->dst_stage != VK_PIPELINE_STAGE_TRANSFER_BIT) return VK_ERROR_INITIALIZATION_FAILED;
                for (uint32_t i = 0; i < command->wait_event_count; ++i)
                    if (!command->wait_events[i] ||
                        find_event(device, command->wait_events[i]) !=
                            command->wait_events[i]) return VK_ERROR_INITIALIZATION_FAILED;
            }
            for (uint32_t i = 0; i < command->buffer_barrier_count; ++i) {
                VkBuffer b = command->buffer_barriers[i].buffer;
                if (!b || b->owner != device || !b->live || b->destroy_requested ||
                    !b->memory || b->memory->freed || !b->allocation) return VK_ERROR_INITIALIZATION_FAILED;
            }
            for (uint32_t i = 0; i < command->image_barrier_count; ++i) {
                const VkImageMemoryBarrier &barrier = command->image_barriers[i];
                VkImage image = barrier.image;
                auto *planned = image && image->owner == device && image->live ?
                    submission_layout(submission, image) : nullptr;
                if (image && image->owner == device && image->live && !planned)
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                if (!image || image->owner != device || !image->live || !image->storage ||
                    !image->storage->allocation || !planned) return VK_ERROR_INITIALIZATION_FAILED;
                if (!command->barrier2_no_layout_transition) {
                    const VkResult moved = transition_barrier_layers(submission, image,
                        barrier.subresourceRange, barrier.oldLayout, barrier.newLayout);
                    if (moved != VK_SUCCESS) return moved;
                }
            }
        } else if ((command->type == osvgpu_recorded_command_type::set_event ||
            command->type == osvgpu_recorded_command_type::reset_event) &&
            graphics_enabled(device)) {
            if (command->dependency2 &&
                    !dependency2_resources_live(device, *command->dependency2))
                return VK_ERROR_INITIALIZATION_FAILED;
            const VkResult result = validate_event_command(device, submission, *command);
            if (result != VK_SUCCESS) return result;
        } else if (command->type == osvgpu_recorded_command_type::set_event ||
            command->type == osvgpu_recorded_command_type::reset_event) {
            if (!command->event || find_event(device, command->event) != command->event ||
                command->event_stage != VK_PIPELINE_STAGE_TRANSFER_BIT) return VK_ERROR_INITIALIZATION_FAILED;
        } else if (host_write_command(*command)) {
            const VkResult result = validate_host_write_command(device, submission, *command);
            if (result != VK_SUCCESS) return result;
        } else if (query_command(*command)) {
            if (!graphics_enabled(device) || !recorded_query_pool(device, *command))
                return VK_ERROR_INITIALIZATION_FAILED;
        } else return VK_ERROR_INITIALIZATION_FAILED;
    }
    return VK_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
static int fixture_submit_allocations_before_failure = -1;
extern "C" void osvgpu_vulkan_fixture_fail_submit_allocation_after(int count)
{
    fixture_submit_allocations_before_failure = count;
}
#endif

template <typename T>
static T *allocate_submit_array(uint32_t count)
{
#ifdef OSVGPU_WDDM_FIXTURE
    if (fixture_submit_allocations_before_failure == 0) return nullptr;
    if (fixture_submit_allocations_before_failure > 0)
        --fixture_submit_allocations_before_failure;
#endif
    return allocate_vulkan_array<T>(nullptr, count);
}

template <typename T>
static T *copy_submit_array(const T *values, uint32_t count)
{
    if (!count) return nullptr;
    auto *copy = allocate_submit_array<T>(count);
    if (copy) std::memcpy(copy, values, sizeof(T) * count);
    return copy;
}

osvgpu_submit_inputs::~osvgpu_submit_inputs()
{
    for (uint32_t i = 0; i < initialized; ++i) {
        const auto &batch = batches[i];
        std::free(const_cast<VkSemaphore *>(batch.pWaitSemaphores));
        std::free(const_cast<VkPipelineStageFlags *>(batch.pWaitDstStageMask));
        std::free(const_cast<VkCommandBuffer *>(batch.pCommandBuffers));
        std::free(const_cast<VkSemaphore *>(batch.pSignalSemaphores));
    }
    std::free(batches);
}

static bool singleton_submit_group(const VkSubmitInfo &submit, const VkDeviceGroupSubmitInfo &group)
{
    if (group.waitSemaphoreCount != submit.waitSemaphoreCount ||
        group.commandBufferCount != submit.commandBufferCount ||
        group.signalSemaphoreCount != submit.signalSemaphoreCount ||
        (group.waitSemaphoreCount && !group.pWaitSemaphoreDeviceIndices) ||
        (group.commandBufferCount && !group.pCommandBufferDeviceMasks) ||
        (group.signalSemaphoreCount && !group.pSignalSemaphoreDeviceIndices))
        return false;
    for (uint32_t i = 0; i < group.waitSemaphoreCount; ++i)
        if (group.pWaitSemaphoreDeviceIndices[i] != 0) return false;
    for (uint32_t i = 0; i < group.commandBufferCount; ++i)
        if (group.pCommandBufferDeviceMasks[i] > 1) return false;
    for (uint32_t i = 0; i < group.signalSemaphoreCount; ++i)
        if (group.pSignalSemaphoreDeviceIndices[i] != 0) return false;
    return true;
}

VkResult osvgpu_submit_inputs::copy(VkDevice device, uint32_t count, const VkSubmitInfo *source)
{
    if (!count) return VK_SUCCESS;
    batches = allocate_submit_array<VkSubmitInfo>(count);
    if (!batches) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &src = source[i];
        if (src.sType != VK_STRUCTURE_TYPE_SUBMIT_INFO ||
            (src.waitSemaphoreCount && (!src.pWaitSemaphores || !src.pWaitDstStageMask)) ||
            (src.commandBufferCount && !src.pCommandBuffers) ||
            (src.signalSemaphoreCount && !src.pSignalSemaphores))
            return VK_ERROR_INITIALIZATION_FAILED;
        bool timeline_present = false;
        const VkDeviceGroupSubmitInfo *group = nullptr;
        const VkResult chain_result = walk_create_info_chain(src.pNext,
            [&](const VkBaseInStructure &node) {
                if (node.sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
                    if (osvgpu_device_api_version < VK_API_VERSION_1_1 &&
                        !device->device_group_enabled && node.pNext)
                        return VK_ERROR_INITIALIZATION_FAILED;
                    timeline_present = true;
                    return VK_SUCCESS;
                }
                if ((osvgpu_device_api_version >= VK_API_VERSION_1_1 || device->device_group_enabled) &&
                    node.sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO) {
                    group = &reinterpret_cast<const VkDeviceGroupSubmitInfo &>(node);
                    return singleton_submit_group(src, *group)
                        ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
                }
                if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
                    node.sType == VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO)
                    return reinterpret_cast<const VkProtectedSubmitInfo &>(node).protectedSubmit
                        ? VK_ERROR_FEATURE_NOT_PRESENT : VK_SUCCESS;
                return VK_ERROR_INITIALIZATION_FAILED;
            });
        if (chain_result != VK_SUCCESS) return chain_result;

        auto &dst = batches[i];
        dst = src;
        // Keep the wait and signal lists even if the group masks omit all commands.
        dst.pNext = timeline_present ? src.pNext : nullptr;
        dst.pWaitSemaphores = copy_submit_array(src.pWaitSemaphores, src.waitSemaphoreCount);
        dst.pWaitDstStageMask = copy_submit_array(src.pWaitDstStageMask, src.waitSemaphoreCount);
        auto *commands = copy_submit_array(src.pCommandBuffers, src.commandBufferCount);
        dst.pCommandBuffers = commands;
        dst.pSignalSemaphores = copy_submit_array(src.pSignalSemaphores, src.signalSemaphoreCount);
        ++initialized;
        if ((src.waitSemaphoreCount && (!dst.pWaitSemaphores || !dst.pWaitDstStageMask)) ||
            (src.commandBufferCount && !dst.pCommandBuffers) ||
            (src.signalSemaphoreCount && !dst.pSignalSemaphores))
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        if (group) {
            dst.commandBufferCount = 0;
            for (uint32_t j = 0; j < src.commandBufferCount; ++j) {
                if (group->pCommandBufferDeviceMasks[j])
                    commands[dst.commandBufferCount++] = src.pCommandBuffers[j];
            }
        }
    }
    return VK_SUCCESS;
}

#include "vulkan/queue_worker.inc"

static VKAPI_ATTR VkResult VKAPI_CALL queue_submit(VkQueue queue, uint32_t count,
    const VkSubmitInfo *submits, VkFence fence)
{
    if (!queue || !queue->owner || (count && !submits))
        return VK_ERROR_INITIALIZATION_FAILED;
    VkDevice device = queue->owner;
    // Queue order: an earlier submission on the worker retires first.
    join_queue_worker(device);

    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->lost) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
#ifndef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    if (device->timeline_semaphore_enabled) {
        const VkResult result = enqueue_timeline_submit(device, count, submits, fence);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return result;
    }
#else
    if (!count && !fence && device->timeline_head) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_SUCCESS;
    }
#endif
    if (device->queue_busy
#ifdef OSVGPU_WDDM_FIXTURE
        || device->timeline_progressing
#endif
        ) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
#ifdef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    if (timeline_fifo_submit(device, count, submits)) {
        const bool owns_timeline_progress = !device->queue_busy &&
            !device->timeline_progressing;
        const VkResult result = enqueue_timeline_submit(device, count, submits, fence);
        if (owns_timeline_progress) finish_timeline_progress(device);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return result;
    }
    if (device->timeline_head) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
#endif
    // Reserve the cleanup owner before dropping sync_lock. Host signals that
    // arrive while the reaper walks device lists request a second drain pass.
#ifdef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    device->timeline_progressing = true;
    finish_timeline_progress(device);
#endif
    device->queue_busy = true;
    ReleaseSRWLockExclusive(&device->sync_lock);
#ifndef OSVGPU_WDDM_FIXTURE
    retry_pending_staging(device->transfer);
    retry_device_buffer_destroys(device);
#endif
    // On the heap: the queue worker may outlive this call with it.
    struct submission_owner {
        osvgpu_submission *item;
        ~submission_owner() { delete item; }
    } owned{new (std::nothrow) osvgpu_submission{}};
    if (!owned.item) {
        AcquireSRWLockExclusive(&device->sync_lock);
        device->queue_busy = false;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    osvgpu_submission &submission = *owned.item;
    const VkResult input_result = submission.inputs.copy(device, count, submits);
    AcquireSRWLockExclusive(&device->sync_lock);
    if (input_result != VK_SUCCESS || device->lost) {
        const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST : input_result;
        device->queue_busy = false;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return result;
    }
    submits = submission.inputs.batches;
    bool valid = true;
    VkResult validation_result = VK_SUCCESS;
    VkFence submit_fence = VK_NULL_HANDLE;
    if (fence) {
        submit_fence = find_fence(device, fence);
        if (!submit_fence || submit_fence->signaled || submit_fence->in_flight)
            valid = false;
    }

    // Model each batch's binary-semaphore operation order before touching GPU
    // state. This accepts a signal in an earlier batch followed by a wait in a
    // later batch, while ensuring every wait has one available prior signal.
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
#ifdef OSVGPU_WDDM_FIXTURE
        validation_result = snapshot_timeline_submit_values(device, submission, i);
        if (validation_result != VK_SUCCESS) {
            valid = false;
            break;
        }
#endif
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j) {
            osvgpu_submission_semaphore *semaphore = nullptr;
            if (!wddm_wait_stage_mask_valid(device, batch.pWaitDstStageMask[j])) {
                valid = false;
                break;
            }
            validation_result = reserve_planned_semaphore(device, submission, batch.pWaitSemaphores[j], semaphore);
            if (validation_result != VK_SUCCESS || !semaphore->planned_signaled) {
                valid = false;
                break;
            }
            semaphore->planned_signaled = false;
        }
        if (!valid) break;
        for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j) {
            osvgpu_submission_semaphore *semaphore = nullptr;
            validation_result = reserve_planned_semaphore(device, submission, batch.pSignalSemaphores[j], semaphore);
            if (validation_result != VK_SUCCESS || semaphore->planned_signaled) {
                valid = false;
                break;
            }
            semaphore->planned_signaled = true;
        }
        if (!valid) break;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        bool suspended = false;
        osvgpu_render_scope pending{};
#endif
        for (uint32_t j = 0; j < batch.commandBufferCount; ++j) {
            auto *buffer = batch.pCommandBuffers[j];
            if (!buffer || !buffer->live || buffer->owner != device || !buffer->pool ||
                buffer->pool->owner != device || !buffer->pool->live ||
                buffer->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
                buffer->state != osvgpu_command_state::executable ||
                ((buffer->usage & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) &&
                    buffer->submitted_once))
            {
                valid = false;
                break;
            }
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
            if (!validate_dynamic_batch_buffer(buffer, suspended, pending)) {
                valid = false;
                break;
            }
#endif
            validation_result = validate_recorded_stream(device, submission, buffer, nullptr);
            if (validation_result != VK_SUCCESS) {
                valid = false;
                break;
            }
        }
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        if (suspended) valid = false;
#endif
        if (!valid) break;
    }
    if (!valid) {
        release_submission_layouts(submission, false);
        release_submission_commands(submission, false);
        release_submit_reservations(submission);
        device->queue_busy = false;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return validation_result == VK_SUCCESS ? VK_ERROR_INITIALIZATION_FAILED : validation_result;
    }
    if (submit_fence) {
        submit_fence->in_flight = true;
        submission.fence = submit_fence;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);

    const VkResult staging_result = prepare_all_staged_commands(device, submission, count, submits);
    if (staging_result != VK_SUCCESS) {
        AcquireSRWLockExclusive(&device->sync_lock);
        release_submission_layouts(submission, false);
        release_submission_commands(submission, false);
        release_submit_reservations(submission);
        device->queue_busy = false;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return staging_result;
    }

    if (queue_worker_enabled() && worker_submission(count, submits) &&
            start_queue_worker(device, owned.item)) {
        owned.item = nullptr; // the worker's now
        return VK_SUCCESS;
    }
    return run_submission(device, submission);
}


#include "vulkan/synchronization2.inc"

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_fixture_set_buffer_gpu_address(
    VkBuffer buffer, uint64_t address)
{
    if (buffer) buffer->gpu_address = address;
}

extern "C" ICD_EXPORT VkDeviceAddress WINAPI osvgpu_vulkan_fixture_buffer_gpu_address(
    VkDevice device, VkBuffer buffer)
{
    VkDeviceAddress address = 0;
    return checked_buffer_device_address(device, buffer, address) ? address : 0;
}

extern "C" ICD_EXPORT NTSTATUS osvgpu_vulkan_fixture_attach_buffers(VkDevice device,
    void *source, void *destination, VkBuffer *source_handle, VkBuffer *destination_handle)
{
    if (!device || !source || !destination || !source_handle || !destination_handle ||
        source == destination) return STATUS_INVALID_PARAMETER;
    auto &state = device->transfer->backend;
    if (!state.context || state.buffers[0].backing || state.buffers[1].backing)
        return STATUS_INVALID_PARAMETER;
    state.buffers[0].backing = source;
    state.buffers[1].backing = destination;
    NTSTATUS status = osvgpu_create_probe_buffer(state.device, source,
        state.buffers[0].allocation, state.buffers[0].owned, transfer_calls());
    if (status != STATUS_SUCCESS) return status;
    status = osvgpu_create_probe_buffer(state.device, destination,
        state.buffers[1].allocation, state.buffers[1].owned, transfer_calls());
    if (status != STATUS_SUCCESS) return status;
    device->fixture_memories[0] = {};
    device->fixture_memories[1] = {};
    device->fixture_memories[0].owner = device;
    device->fixture_memories[0].backing = source;
    device->fixture_memories[0].size = osvgpu_probe_buffer_bytes;
    device->fixture_memories[0].buffer_refs = 1;
    device->fixture_memories[1].owner = device;
    device->fixture_memories[1].backing = destination;
    device->fixture_memories[1].size = osvgpu_probe_buffer_bytes;
    device->fixture_memories[1].buffer_refs = 1;
    device->buffers[0] = {};
    device->buffers[0].owner = device;
    device->buffers[0].slot = 0;
    device->buffers[0].memory = &device->fixture_memories[0];
    device->buffers[0].size = osvgpu_probe_buffer_bytes;
    device->buffers[0].usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    device->buffers[0].allocation = state.buffers[0].allocation;
    device->buffers[0].live = true;
    device->buffers[1] = {};
    device->buffers[1].owner = device;
    device->buffers[1].slot = 1;
    device->buffers[1].memory = &device->fixture_memories[1];
    device->buffers[1].size = osvgpu_probe_buffer_bytes;
    device->buffers[1].usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    device->buffers[1].allocation = state.buffers[1].allocation;
    device->buffers[1].live = true;
    *source_handle = &device->buffers[0];
    *destination_handle = &device->buffers[1];
    return STATUS_SUCCESS;
}
#endif

#ifdef OSVGPU_GDI_PRESENT
static VKAPI_ATTR VkResult VKAPI_CALL get_surface_support(VkPhysicalDevice physical,
    uint32_t family, VkSurfaceKHR surface, VkBool32 *supported);
#include "vulkan/gdi_swapchain.inc"
#endif

static VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice device,
    const VkAllocationCallbacks *)
{
    if (!device) return;
    join_queue_worker(device);
    AcquireSRWLockExclusive(&device->sync_lock);
    device->memory_tearing_down = true;
    while (compute_tiles_enabled(device) && device->queue_busy)
        SleepConditionVariableSRW(&device->sync_changed, &device->sync_lock, INFINITE, 0);
#ifndef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    if (device->timeline_worker) {
        device->timeline_worker_stop = true;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        WaitForSingleObject(device->timeline_worker, INFINITE);
        CloseHandle(device->timeline_worker);
        AcquireSRWLockExclusive(&device->sync_lock);
    }
#endif
    while (device->timeline_progressing)
        SleepConditionVariableSRW(&device->sync_changed, &device->sync_lock,
            INFINITE, 0);
    while (device->timeline_head) retire_timeline_front(device, false);
    while (device->memory_operations_in_flight)
        SleepConditionVariableSRW(&device->sync_changed, &device->sync_lock,
            INFINITE, 0);
    VkBufferView buffer_views = device->buffer_views;
    device->buffer_views = nullptr;
    for (auto *view = buffer_views; view; view = view->next)
        --view->buffer->view_refs;
    ReleaseSRWLockExclusive(&device->sync_lock);
    clear_queue_debug_labels(&device->queue);
#ifdef OSVGPU_GDI_PRESENT
    release_gdi_swapchains(device);
#endif
    while (buffer_views) {
        VkBufferView view = buffer_views;
        buffer_views = view->next;
        debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_BUFFER_VIEW,
            debug_utils_handle_key(view));
        free_vulkan_object(view, view->allocator);
    }
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDescriptorPool descriptor_pools = device->descriptor_pools;
    VkPipeline pipelines = device->pipelines;
    VkDescriptorUpdateTemplate descriptor_templates = device->descriptor_update_templates;
    VkPipelineLayout pipeline_layouts = device->pipeline_layouts;
    VkDescriptorSetLayout descriptor_set_layouts = device->descriptor_set_layouts;
    device->descriptor_pools = nullptr;
    device->pipelines = VK_NULL_HANDLE;
    device->descriptor_update_templates = nullptr;
    device->pipeline_layouts = nullptr;
    device->descriptor_set_layouts = nullptr;
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (descriptor_pools) {
        VkDescriptorPool pool = descriptor_pools;
        descriptor_pools = pool->next;
        release_descriptor_pool(pool, pool->allocator, pool->allocator);
    }
    while (descriptor_templates) {
        VkDescriptorUpdateTemplate item = descriptor_templates;
        descriptor_templates = item->next;
        release_descriptor_update_template(item, item->allocator);
    }
    while (pipeline_layouts) {
        VkPipelineLayout layout = pipeline_layouts;
        pipeline_layouts = layout->next;
        release_pipeline_layout(layout, layout->allocator);
    }
    while (descriptor_set_layouts) {
        VkDescriptorSetLayout layout = descriptor_set_layouts;
        descriptor_set_layouts = layout->next;
        release_descriptor_set_layout(layout, layout->allocator);
    }
    release_device_render_objects(device);
    release_device_query_pools(device);
    destroy_device_validation_caches(device);
    destroy_device_markers(device);
    release_report_page(device->transfer, device->calibration_report);
    device->calibration_report = nullptr;
    release_device_host_objects(device);
    AcquireSRWLockExclusive(&device->command_pool_lock);
    VkCommandPool pool = device->command_pools;
    device->command_pools = nullptr;
    ReleaseSRWLockExclusive(&device->command_pool_lock);
    while (pool) {
        VkCommandPool next_pool = pool->next;
        VkCommandBuffer buffer = pool->buffers;
        while (buffer) {
            VkCommandBuffer next_buffer = buffer->next;
            free_recorded_commands(buffer);
            free_vulkan_object(buffer, pool->allocator);
            buffer = next_buffer;
        }
        free_vulkan_object(pool, pool->allocator);
        pool = next_pool;
    }
    while (pipelines) {
        VkPipeline pipeline = pipelines;
        pipelines = pipeline->next;
        release_pipeline(pipeline);
    }
    while (device->images) {
        // Views the application leaked together with their image.
        while (device->images->views)
            destroy_image_view(device, device->images->views, nullptr);
        destroy_image(device, device->images, nullptr);
    }
    AcquireSRWLockExclusive(&device->sync_lock);
    VkFence fence = device->fences;
    device->fences = nullptr;
    while (fence) {
        VkFence next = fence->next;
        free_vulkan_object(fence, fence->allocator);
        fence = next;
    }
    VkSemaphore semaphore = device->semaphores;
    device->semaphores = nullptr;
    while (semaphore) {
        VkSemaphore next = semaphore->next;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        release_win32_semaphore(semaphore);
#endif
        free_vulkan_object(semaphore, semaphore->allocator);
        semaphore = next;
    }
    VkShaderModule module = device->shader_modules;
    device->shader_modules = nullptr;
    VkSampler sampler = device->samplers;
    device->samplers = nullptr;
    device->sampler_count = 0;
    VkEvent event = device->events;
    device->events = nullptr;
    VkPipelineCache cache = device->pipeline_caches;
    device->pipeline_caches = nullptr;
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (module) {
        VkShaderModule next = module->next;
        const VkAllocationCallbacks allocator = module->allocator;
        if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, module->code);
        else std::free(module->code);
        free_vulkan_object(module, allocator);
        module = next;
    }
    while (sampler) {
        VkSampler next = sampler->next;
        free_vulkan_object(sampler, sampler->allocator);
        sampler = next;
    }
    while (event) {
        VkEvent next = event->next;
        release_dependency2(event->dependency2);
        free_vulkan_object(event, event->allocator);
        event = next;
    }
    while (cache) {
        VkPipelineCache next = cache->next;
        cache->owner = nullptr;
        free_pipeline_cache_bytes(cache->allocator, cache->data);
        free_vulkan_object(cache, cache->allocator);
        cache = next;
    }
    while (device->debug_utils_metadata) {
        auto *item = device->debug_utils_metadata;
        device->debug_utils_metadata = item->next;
        debug_utils_free_metadata(device, item);
    }
    while (device->owned_buffers) {
        VkBuffer buffer = device->owned_buffers;
        NTSTATUS status = STATUS_SUCCESS;
        if (buffer->allocation)
            status = destroy_vulkan_buffer_backing(
                device->transfer->backend.device, buffer, buffer->allocation);
        unlink_buffer(device, buffer);
        if (status == STATUS_SUCCESS) {
            buffer->allocation = 0;
            buffer->live = false;
            release_buffer_object(buffer);
        } else {
            buffer->live = false;
            buffer->destroy_requested = true;
            buffer->owner = nullptr;
            buffer->next = device->transfer->pending_buffers;
            device->transfer->pending_buffers = buffer;
        }
    }
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDeviceMemory memory = device->memories;
    device->memories = nullptr;
    device->memory_allocation_count = 0;
    osvgpu_process_memory_bytes -= device->allocated_memory_bytes;
    device->allocated_memory_bytes = 0;
    for (VkDeviceMemory item = memory; item; item = item->next) {
        item->owner = nullptr;
        item->freed = true;
        item->mapped = false;
        item->mapped_offset = item->mapped_size = 0;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (memory) {
        VkDeviceMemory next = memory->next;
        memory->next = nullptr;
        if (!memory->buffer_refs && !memory->image_refs)
            release_memory_object(nullptr, memory, false, false);
        memory = next;
    }
    retire_transfer(device->transfer);
    const VkAllocationCallbacks allocator = device->allocator;
    device->~VkDevice_T();
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, device);
    else std::free(device);
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL create_device(
    VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkDevice *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
#ifdef _WIN32
    if (!physical || !physical->instance ||
        !owns_physical(physical) ||
        !info || info->sType != VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO ||
        info->flags || info->enabledLayerCount ||
        info->queueCreateInfoCount != 1 || !info->pQueueCreateInfos ||
        (info->enabledExtensionCount && !info->ppEnabledExtensionNames)) {
        osvgpu_icd_debug("create_device: create info rejected, queue infos", info ? info->queueCreateInfoCount : ~0ul);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    bool maintenance1_enabled = false;
    bool memory_budget_enabled = false, dedicated_allocation_enabled = false;
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    bool dynamic_rendering_extension = false;
    VkBool32 dynamic_rendering_feature = VK_FALSE;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    bool depth_stencil_resolve_enabled = false;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && !defined(OSVGPU_RECORDING_FIXTURE)
    bool maintenance2_enabled = false;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    bool renderpass2_enabled = false;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    bool multiview_extension = false;
    bool multiview_requested = false;
#endif
    bool maintenance3_enabled = false;
    bool bind_memory2_enabled = false;
    bool device_group_enabled = false;
    bool memory_requirements2_enabled = false;
    bool map_memory2_enabled = false;
    bool copy_commands2_enabled = false;
    bool format_feature_flags2_enabled = false;
    bool host_image_copy_enabled = false;
    bool tooling_info_enabled = false;
    bool pci_bus_info_enabled = false;
    uint32_t global_priority_enabled = 0; // vulkan/global_priority.inc
    bool global_priority_query_requested = false;
    bool image_format_list_enabled = false; // No command or object depends on it.
    bool private_data_enabled = false;
    bool private_data_feature_requested = false;
    bool host_query_reset_feature_requested = false;
    bool synchronization2_feature_requested = false;
    bool deferred_host_operations_enabled = false;
    VkBool32 dynamic_state_feature_requested = VK_FALSE; // vulkan/raster_state.inc
    uint32_t output_features = 0; // vulkan/output_state.inc
    VkBool32 index_type_uint8_requested = VK_FALSE;
    uint32_t index_type_uint8_enabled = 0;
    bool list_restart_extension_enabled = false;
    bool depth_clip_extension_enabled = false;
    bool depth_clip_control_extension_enabled = false;
    bool dynamic_state2_requested = false, dynamic_state3_requested = false;
    bool memory_priority_enabled = false;
    bool pageable_memory_enabled = false;
    bool buffer_marker_enabled = false;
    bool calibrated_ext_enabled = false, calibrated_khr_enabled = false;
    bool memory_priority_feature_requested = false;
    bool pageable_memory_feature_requested = false;
    bool timeline_extension_enabled = false;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    bool external_memory = false, external_memory_win32 = false;
    bool external_semaphore = false, external_semaphore_win32 = false;
#endif
    bool timeline_feature_present = false;
    bool timeline_feature_enabled = false;
    // VkDevicePrivateDataCreateInfo may appear more than once, and the sum of
    // the requested slots is reserved. The sum is 64 bits wide so that large
    // requests cannot wrap around to a small one.
    uint64_t private_data_slots_requested = 0;
    uint32_t restriction_enabled = 0, restriction_features = 0;
    uint32_t draw_requested = 0; // osvgpu_draw_feature_*
    // vulkan/pipeline_introspection.inc: requested features, then extensions.
    osvgpu_introspection_device introspection{};
    bool host_image_copy_feature = false;
    /* The loader links its own VkLayerDeviceCreateInfo records into this
     * chain before it reaches the driver, and the specification requires
     * unrecognised structures to be skipped. Only a recognised request for
     * something this device lacks is an error. */
    const VkResult chain_result = walk_create_info_chain(info->pNext,
        [&](const VkBaseInStructure &node) {
            if ((osvgpu_device_api_version >= VK_API_VERSION_1_1 ||
                 physical->instance->device_group_creation_enabled) &&
                node.sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO) {
                const auto &group = reinterpret_cast<const VkDeviceGroupDeviceCreateInfo &>(node);
                return !group.physicalDeviceCount || (group.physicalDeviceCount == 1 &&
                    group.pPhysicalDevices && group.pPhysicalDevices[0] == physical)
                    ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
            }
#ifdef OSVGPU_RECORDING_FIXTURE
            // Checked by osvgpu_profile_negotiate once the extensions are known.
            if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 ||
                osvgpu_profile_feature_struct(node.sType)) return VK_SUCCESS;
#else
            if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
                requests_unsupported_core11_features(node))
                return VK_ERROR_FEATURE_NOT_PRESENT;
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
            if (!output_requested_features(node, output_features, dynamic_state2_requested,
                    dynamic_state3_requested, physical_fragment_restriction_supported(physical)))
                return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
            if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES) {
                const auto &features = reinterpret_cast<const VkPhysicalDeviceMultiviewFeatures &>(node);
                if (features.multiviewGeometryShader || features.multiviewTessellationShader)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                multiview_requested = features.multiview != VK_FALSE;
                return VK_SUCCESS;
            }
#endif
            if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT) {
                const auto &feature = reinterpret_cast<const VkPhysicalDeviceDepthClipControlFeaturesEXT &>(node);
                if (feature.depthClipControl > VK_TRUE) return VK_ERROR_FEATURE_NOT_PRESENT;
                if (feature.depthClipControl) output_features |= osvgpu_output_depth_clip_control;
            } else if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT) {
                const auto &feature = reinterpret_cast<const VkPhysicalDeviceDepthClipEnableFeaturesEXT &>(node);
                if (feature.depthClipEnable > VK_TRUE) return VK_ERROR_FEATURE_NOT_PRESENT;
                if (feature.depthClipEnable) output_features |= osvgpu_output_depth_clip_enable;
            } else if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT) {
                const auto &feature = reinterpret_cast<
                    const VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT &>(node);
                if (feature.primitiveTopologyPatchListRestart || feature.primitiveTopologyListRestart > VK_TRUE)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                if (feature.primitiveTopologyListRestart) output_features |= osvgpu_output_list_restart;
            } else if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_KHR) {
                index_type_uint8_requested = reinterpret_cast<
                    const VkPhysicalDeviceIndexTypeUint8FeaturesKHR &>(node).indexTypeUint8;
                if (index_type_uint8_requested > VK_TRUE)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
            } else if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
                if (info->pEnabledFeatures || !read_graphics_core_features(physical,
                        reinterpret_cast<const VkPhysicalDeviceFeatures2 &>(node).features,
                        draw_requested, output_features)) {
                    osvgpu_icd_debug("create_device: unsupported features requested", 0);
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
            } else if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES) {
                dynamic_rendering_feature = reinterpret_cast<
                    const VkPhysicalDeviceDynamicRenderingFeatures &>(node).dynamicRendering;
                if (dynamic_rendering_feature != VK_FALSE && dynamic_rendering_feature != VK_TRUE)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
            } else if (osvgpu_is_draw_feature_struct(node.sType)) {
                if (!osvgpu_read_draw_features(node, draw_requested))
                    return VK_ERROR_FEATURE_NOT_PRESENT;
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES) {
                private_data_feature_requested = reinterpret_cast<
                    const VkPhysicalDevicePrivateDataFeatures &>(node).privateData == VK_TRUE;
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES) {
                host_query_reset_feature_requested = reinterpret_cast<
                    const VkPhysicalDeviceHostQueryResetFeatures &>(node).hostQueryReset ==
                    VK_TRUE;
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES) {
                synchronization2_feature_requested = reinterpret_cast<
                    const VkPhysicalDeviceSynchronization2Features &>(node).synchronization2 ==
                    VK_TRUE;
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT) {
                memory_priority_feature_requested = reinterpret_cast<
                    const VkPhysicalDeviceMemoryPriorityFeaturesEXT &>(node)
                    .memoryPriority == VK_TRUE;
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT) {
                pageable_memory_feature_requested = reinterpret_cast<
                    const VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT &>(node)
                    .pageableDeviceLocalMemory == VK_TRUE;
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GLOBAL_PRIORITY_QUERY_FEATURES_KHR) {
                const VkBool32 query = reinterpret_cast<
                    const VkPhysicalDeviceGlobalPriorityQueryFeaturesKHR &>(node)
                    .globalPriorityQuery;
                if (query > VK_TRUE) return VK_ERROR_FEATURE_NOT_PRESENT;
                global_priority_query_requested |= query == VK_TRUE;
            } else if (node.sType == VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO) {
                private_data_slots_requested += reinterpret_cast<
                    const VkDevicePrivateDataCreateInfo &>(node).privateDataSlotRequestCount;
            } else if (introspection_feature_struct(node.sType)) {
                if (physical->instance->properties2_enabled && physical_graphics_enabled(physical))
                    read_introspection_feature(node, introspection);
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT) {
                dynamic_state_feature_requested = reinterpret_cast<
                    const VkPhysicalDeviceExtendedDynamicStateFeaturesEXT &>(node).
                    extendedDynamicState;
            } else if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT) {
                if (reinterpret_cast<const VkPhysicalDeviceHostImageCopyFeaturesEXT &>(
                        node).hostImageCopy)
                    host_image_copy_feature = true;
            } else {
                const VkResult restriction = read_restriction_feature(physical, node,
                    restriction_features);
                if (restriction != VK_SUCCESS) return restriction;
            }
            if (node.sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
                if (timeline_feature_present) return VK_ERROR_FEATURE_NOT_PRESENT;
                const auto &timeline = reinterpret_cast<
                    const VkPhysicalDeviceTimelineSemaphoreFeatures &>(node);
                timeline_feature_present = true;
                timeline_feature_enabled = timeline.timelineSemaphore == VK_TRUE;
                if (timeline.timelineSemaphore != VK_TRUE &&
                    timeline.timelineSemaphore != VK_FALSE)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            return VK_SUCCESS;
        });
    if (chain_result != VK_SUCCESS) return chain_result;
    bool descriptor_update_template_enabled = false;
    bool push_descriptor_enabled = false;
    bool non_semantic_enabled = false; // No device state: the compiler admits it.
    bool host_query_reset_enabled = false;
    bool debug_marker_enabled = false;
    bool validation_cache_enabled = false;
    bool synchronization2_enabled = false;
    bool pipeline_feedback_enabled = false;
    bool dynamic_state_enabled[3] = {};
#ifdef OSVGPU_RECORDING_FIXTURE
    uint32_t profile_extensions = 0;
#endif
    uint32_t draw_extensions = 0;
#ifdef OSVGPU_GDI_PRESENT
    bool swapchain_enabled = false;
#endif
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const char *extension = info->ppEnabledExtensionNames[i];
        if (!extension) return VK_ERROR_INITIALIZATION_FAILED;
#ifdef OSVGPU_RECORDING_FIXTURE
        if (const uint32_t bit = osvgpu_profile_extension_bit(extension)) {
            if (profile_extensions & bit) return VK_ERROR_INITIALIZATION_FAILED;
            profile_extensions |= bit;
            continue;
        }
#endif
        if (!device_extension_dependencies_met(physical->instance, extension)) {
            osvgpu_icd_debug("create_device: instance dependency not enabled, extension", i);
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
        if (!std::strcmp(extension, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME)) {
            if (!physical_depth_clip_control(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            if (depth_clip_control_extension_enabled) return VK_ERROR_INITIALIZATION_FAILED;
            depth_clip_control_extension_enabled = true;
            continue;
        }
        if (!std::strcmp(extension, VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME)) {
            if (!physical_depth_clip_enable(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            if (depth_clip_extension_enabled) return VK_ERROR_INITIALIZATION_FAILED;
            depth_clip_extension_enabled = true;
            continue;
        }
        if (!std::strcmp(extension, VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME)) {
            if (!physical_list_restart(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            if (list_restart_extension_enabled) return VK_ERROR_INITIALIZATION_FAILED;
            list_restart_extension_enabled = true;
            continue;
        }
        if (const uint32_t bit = global_priority_extension_bit(extension)) {
            if (global_priority_enabled & bit) return VK_ERROR_INITIALIZATION_FAILED;
            global_priority_enabled |= bit;
            continue;
        }
        if (const uint32_t bit = index_type_uint8_extension_bit(extension)) {
            if (!physical_index_type_uint8(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            if (index_type_uint8_enabled & bit) return VK_ERROR_INITIALIZATION_FAILED;
            index_type_uint8_enabled |= bit;
            continue;
        }
        if (const auto *draw = osvgpu_find_draw_extension(extension)) {
            if (!osvgpu_draw_capable(physical) ||
                (draw->bit == osvgpu_draw_ext_shader_parameters &&
                    !physical_shader_draw_parameters(physical)))
                return VK_ERROR_EXTENSION_NOT_PRESENT;
            if (draw_extensions & draw->bit) return VK_ERROR_INITIALIZATION_FAILED;
            draw_extensions |= draw->bit;
            continue;
        }
        bool *enabled = introspection_extension_flag(introspection, extension);
        if (enabled) {}
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
        else if (!std::strcmp(extension, VK_KHR_MULTIVIEW_EXTENSION_NAME)) {
            if (!physical_multiview_supported(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            enabled = &multiview_extension;
        }
#endif
        else if (!std::strcmp(extension, VK_KHR_MAINTENANCE1_EXTENSION_NAME))
            enabled = &maintenance1_enabled;
#if defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && !defined(OSVGPU_RECORDING_FIXTURE)
        else if (!std::strcmp(extension, VK_KHR_MAINTENANCE_2_EXTENSION_NAME)) {
            if (!physical_maintenance2_supported(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            enabled = &maintenance2_enabled;
        }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
        else if (!std::strcmp(extension, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME)) {
            if (!physical_renderpass2_supported(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            enabled = &renderpass2_enabled;
        }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
        else if (!std::strcmp(extension, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME)) {
            if (!physical_depth_stencil_resolve_supported(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            enabled = &depth_stencil_resolve_enabled;
        }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
        else if (!std::strcmp(extension, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME)) {
            if (!physical_depth_stencil_resolve_supported(physical))
                return VK_ERROR_EXTENSION_NOT_PRESENT;
            enabled = &dynamic_rendering_extension;
        }
#endif
        else if (!std::strcmp(extension, VK_KHR_MAINTENANCE3_EXTENSION_NAME))
            enabled = &maintenance3_enabled;
        else if (!std::strcmp(extension, VK_KHR_BIND_MEMORY_2_EXTENSION_NAME))
            enabled = &bind_memory2_enabled;
        else if (!std::strcmp(extension, VK_KHR_DEVICE_GROUP_EXTENSION_NAME) &&
                 physical_device_group_supported(physical))
            enabled = &device_group_enabled;
        else if (!std::strcmp(extension, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME))
            enabled = &memory_requirements2_enabled;
        else if (!std::strcmp(extension, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME))
            enabled = &map_memory2_enabled;
        else if (!std::strcmp(extension, VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME))
            enabled = &copy_commands2_enabled;
        else if (!std::strcmp(extension, VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME))
            enabled = &format_feature_flags2_enabled;
        else if (!std::strcmp(extension, VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME))
            enabled = &host_image_copy_enabled;
        else if (!std::strcmp(extension, VK_EXT_TOOLING_INFO_EXTENSION_NAME))
            enabled = &tooling_info_enabled;
        else if (!std::strcmp(extension, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME) && physical->has_pci_address)
            enabled = &pci_bus_info_enabled;
        else if (!std::strcmp(extension, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME))
            enabled = &image_format_list_enabled;
        else if (!std::strcmp(extension, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
            enabled = &timeline_extension_enabled;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        else if (!std::strcmp(extension, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME) &&
                 physical_win32_texture(physical))
            enabled = &external_memory;
        else if (!std::strcmp(extension, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) &&
                 physical_win32_texture(physical))
            enabled = &external_memory_win32;
        else if (!std::strcmp(extension, VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME) && physical_win32_fence(physical))
            enabled = &external_semaphore;
        else if (!std::strcmp(extension, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME) && physical_win32_fence(physical))
            enabled = &external_semaphore_win32;
#endif
        else if (!std::strcmp(extension, VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME))
            enabled = &descriptor_update_template_enabled;
        else if (!std::strcmp(extension, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME) &&
                 physical_graphics_enabled(physical))
            enabled = &host_query_reset_enabled;
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE)
        else if (!std::strcmp(extension, VK_EXT_VALIDATION_CACHE_EXTENSION_NAME))
            enabled = &validation_cache_enabled;
#endif
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE) && !defined(OSVGPU_DEBUG_REPORT_MUTED_FIXTURE)
        else if (!std::strcmp(extension, VK_EXT_DEBUG_MARKER_EXTENSION_NAME))
            enabled = &debug_marker_enabled;
#endif
#ifndef OSVGPU_RECORDING_FIXTURE
        else if (!std::strcmp(extension, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME) &&
                 physical_graphics_enabled(physical))
            enabled = &synchronization2_enabled;
#endif
        else if (!std::strcmp(extension, VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME) &&
                 physical_graphics_enabled(physical))
            enabled = &pipeline_feedback_enabled;
        else if (!std::strcmp(extension, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) &&
                 physical_push_descriptor_supported(physical))
            enabled = &push_descriptor_enabled;
        else if (!std::strcmp(extension, VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME) &&
                 physical_graphics_enabled(physical))
            enabled = &non_semantic_enabled;
        else if (!std::strcmp(extension, VK_EXT_PRIVATE_DATA_EXTENSION_NAME))
            enabled = &private_data_enabled;
        else if (!std::strcmp(extension, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME))
            enabled = &deferred_host_operations_enabled;
        else if (!std::strcmp(extension, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME))
            enabled = &memory_priority_enabled;
        else if (!std::strcmp(extension, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME))
            enabled = &pageable_memory_enabled;
        else if (!std::strcmp(extension, VK_AMD_BUFFER_MARKER_EXTENSION_NAME))
            enabled = &buffer_marker_enabled;
        else if (!std::strcmp(extension, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
            enabled = &memory_budget_enabled;
        else if (!std::strcmp(extension, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME))
            enabled = &dedicated_allocation_enabled;
        else if (!std::strcmp(extension, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) &&
                 physical_calibrated_timestamps_supported(physical))
            enabled = &calibrated_ext_enabled;
        else if (!std::strcmp(extension, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) &&
                 physical_calibrated_timestamps_supported(physical))
            enabled = &calibrated_khr_enabled;
#ifdef OSVGPU_GDI_PRESENT
        else if (!std::strcmp(extension, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            if (!gdi_swapchain_offer(physical)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            enabled = &swapchain_enabled;
        }
#endif
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
        else if (!std::strcmp(extension, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME) &&
                 physical_raster_enabled(physical))
            enabled = &dynamic_state_enabled[0];
        else if (!std::strcmp(extension, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME) &&
                 physical_output_enabled(physical))
            enabled = &dynamic_state_enabled[1];
#else
        else if (!std::strcmp(extension, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME))
            enabled = &dynamic_state_enabled[0];
        else if (!std::strcmp(extension, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME))
            enabled = &dynamic_state_enabled[1];
        else if (!std::strcmp(extension, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME))
            enabled = &dynamic_state_enabled[2];
#endif
        else if (const uint32_t bit = restriction_extension_bit(physical, extension)) {
            if (restriction_enabled & bit) return VK_ERROR_INITIALIZATION_FAILED;
            restriction_enabled |= bit;
            continue;
        }
        else {
            osvgpu_icd_debug(extension, i);
            osvgpu_icd_debug("create_device: extension above is not supported", i);
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
        if (*enabled) return VK_ERROR_INITIALIZATION_FAILED;
        *enabled = true;
    }
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if ((external_semaphore_win32 && !external_semaphore) ||
        (external_memory_win32 && !external_memory))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
    if (timeline_feature_present && !timeline_extension_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (timeline_feature_enabled && !timeline_extension_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if ((output_features & osvgpu_output_depth_clip_control) && !depth_clip_control_extension_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if ((output_features & osvgpu_output_depth_clip_enable) && !depth_clip_extension_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if ((output_features & osvgpu_output_list_restart) && !list_restart_extension_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (index_type_uint8_requested && !index_type_uint8_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (private_data_feature_requested && !private_data_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (host_query_reset_feature_requested && !host_query_reset_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (synchronization2_feature_requested && !synchronization2_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkResult introspection_result =
        resolve_introspection_device(physical, introspection);
    if (introspection_result != VK_SUCCESS) return introspection_result;
    if (copy_commands2_enabled && (!physical->instance->properties2_enabled ||
            !physical_copy_commands2_supported(physical)))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (format_feature_flags2_enabled && (!physical->instance->properties2_enabled ||
            !physical_host_image_copy_supported(physical)))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (multiview_requested && !multiview_extension) return VK_ERROR_FEATURE_NOT_PRESENT;
#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
    if (renderpass2_enabled && osvgpu_device_api_version < VK_API_VERSION_1_1 &&
        (!multiview_extension || !maintenance2_enabled))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (depth_stencil_resolve_enabled && !renderpass2_enabled &&
        osvgpu_device_api_version < VK_API_VERSION_1_2)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (dynamic_rendering_extension && (!depth_stencil_resolve_enabled ||
            !physical->instance->properties2_enabled))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (dynamic_rendering_feature && !dynamic_rendering_extension)
        return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
    // On a 1.0 device its two dependencies have to be enabled with it.
    if (host_image_copy_enabled && (!physical->instance->properties2_enabled ||
            !physical_host_image_copy_supported(physical) || !copy_commands2_enabled ||
            !format_feature_flags2_enabled))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (host_image_copy_feature && !host_image_copy_enabled)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if ((memory_priority_enabled && !physical->instance->properties2_enabled) ||
        (pageable_memory_enabled && !memory_priority_enabled))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    // On a 1.0 device VK_KHR_dedicated_allocation needs
    // VK_KHR_get_memory_requirements2. The budget extension's instance
    // dependency is in vulkan/device_extension_dependencies.inc.
    if (dedicated_allocation_enabled && !memory_requirements2_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    (void)memory_budget_enabled; // A physical-device query: no device state.
    if ((memory_priority_feature_requested && !memory_priority_enabled) ||
        (pageable_memory_feature_requested && !pageable_memory_enabled))
        return VK_ERROR_FEATURE_NOT_PRESENT;
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
    // The feature may be requested only with its extension.
    if (dynamic_state_feature_requested != VK_FALSE &&
        (dynamic_state_feature_requested != VK_TRUE || !dynamic_state_enabled[0]))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if ((dynamic_state2_requested && !dynamic_state_enabled[1]) ||
        (dynamic_state3_requested && (!(restriction_enabled & OSVGPU_RESTRICT_DYNAMIC_STATE3) ||
            !physical_output_enabled(physical))))
        return VK_ERROR_FEATURE_NOT_PRESENT;
#else
    (void)dynamic_state_feature_requested; // That fixture does not check it.
    (void)dynamic_state2_requested;
    (void)dynamic_state3_requested;
    if ((dynamic_state_enabled[0] || dynamic_state_enabled[1] || dynamic_state_enabled[2]) &&
        !physical->instance->properties2_enabled)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
#ifdef OSVGPU_RECORDING_FIXTURE
    const uint32_t device_api = physical->instance->api_version < osvgpu_device_api_version
        ? physical->instance->api_version : osvgpu_device_api_version;
    if (!osvgpu_profile_dependencies_met(profile_extensions, device_api,
            physical->instance->properties2_enabled))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    osvgpu_profile_features features{};
    const VkResult negotiated = osvgpu_profile_negotiate(info, device_api,
        profile_extensions, &features);
    if (negotiated != VK_SUCCESS) return negotiated;
#endif
    restriction_enabled |= restriction_features;
    if (!restriction_request_valid(restriction_enabled))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkDeviceQueueCreateInfo &q = info->pQueueCreateInfos[0];
    if (q.sType != VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO || q.flags ||
        q.queueFamilyIndex || q.queueCount != 1 || !q.pQueuePriorities ||
        !(q.pQueuePriorities[0] >= 0.0f && q.pQueuePriorities[0] <= 1.0f)) {
        osvgpu_icd_debug("create_device: queue request rejected, family", q.queueFamilyIndex);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (!global_priority_enable_valid(global_priority_enabled, global_priority_query_requested))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkResult priority = global_priority_queue_result(q.pNext, global_priority_enabled);
    if (priority != VK_SUCCESS) return priority;
    if (info->pEnabledFeatures &&
        !read_graphics_core_features(physical, *info->pEnabledFeatures, draw_requested, output_features)) {
        osvgpu_icd_debug("create_device: unsupported pEnabledFeatures", 0);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if ((draw_requested & osvgpu_draw_feature_shader_parameters) &&
        (!physical_shader_draw_parameters(physical) ||
            (!(draw_extensions & osvgpu_draw_ext_shader_parameters) &&
                (physical->instance->api_version < VK_API_VERSION_1_1 ||
                    osvgpu_device_api_version < VK_API_VERSION_1_1))))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (draw_extensions & osvgpu_draw_ext_shader_parameters)
        draw_requested |= osvgpu_draw_feature_shader_parameters;
    if (!osvgpu_draw_feature_request_valid(draw_requested, draw_extensions))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (allocator && (!allocator->pfnAllocation || !allocator->pfnFree))
        return VK_ERROR_INITIALIZATION_FAILED;
    retry_pending_transfers();
    auto *transfer = static_cast<osvgpu_transfer_owner *>(std::calloc(1, sizeof(osvgpu_transfer_owner)));
    if (!transfer) return VK_ERROR_OUT_OF_HOST_MEMORY;
    void *storage = allocator ? allocator->pfnAllocation(allocator->pUserData,
        sizeof(VkDevice_T), alignof(VkDevice_T), VK_SYSTEM_ALLOCATION_SCOPE_DEVICE) :
        std::malloc(sizeof(VkDevice_T));
    if (!storage) { std::free(transfer); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    auto *device = new (storage) VkDevice_T{};
    set_loader_magic_value(device);
    set_loader_magic_value(&device->queue);
    InitializeSRWLock(&device->sync_lock);
    InitializeSRWLock(&device->command_pool_lock);
    InitializeSRWLock(&device->private_data_lock);
    InitializeSRWLock(&device->marker_lock);
    InitializeSRWLock(&device->validation_lock);
    InitializeSRWLock(&device->calibration_lock);
    InitializeConditionVariable(&device->sync_changed);
    device->physical = physical;
    device->transfer = transfer;
    device->queue.owner = device;
    device->maintenance1_enabled = maintenance1_enabled;
    device->dedicated_allocation_enabled = dedicated_allocation_enabled;
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    device->dynamic_rendering_extension = dynamic_rendering_extension;
    device->dynamic_rendering_feature = dynamic_rendering_feature;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    device->depth_stencil_resolve_enabled = depth_stencil_resolve_enabled;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && !defined(OSVGPU_RECORDING_FIXTURE)
    device->maintenance2_enabled = maintenance2_enabled;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    device->renderpass2_enabled = renderpass2_enabled;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    device->multiview_enabled = multiview_requested;
#endif
    device->maintenance3_enabled = maintenance3_enabled;
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
    device->dynamic_state_groups = dynamic_state_groups_for(osvgpu_device_api_version,
        dynamic_state_enabled[0], dynamic_state_enabled[1], dynamic_state_enabled[2]);
#else
    device->dynamic_state_groups = dynamic_state_groups_for(osvgpu_device_api_version,
        dynamic_state_enabled[0], dynamic_state_enabled[1], false);
#endif
    device->output_features = output_features;
    device->index_type_uint8_enabled = index_type_uint8_requested == VK_TRUE;
    device->fragment_restriction = restriction_enabled;
    if (restriction_enabled & OSVGPU_RESTRICT_DYNAMIC_STATE3)
        device->dynamic_state_groups |= osvgpu_dynamic_group_eds3_base;
    device->bind_memory2_enabled = bind_memory2_enabled;
    device->device_group_enabled = device_group_enabled;
    device->memory_requirements2_enabled = memory_requirements2_enabled;
    device->map_memory2_enabled = map_memory2_enabled;
    device->copy_commands2_enabled = copy_commands2_enabled;
    device->host_image_copy_enabled = host_image_copy_enabled;
    device->host_image_copy_feature = host_image_copy_feature;
    device->timeline_semaphore_extension_enabled = timeline_extension_enabled;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    device->external_memory_win32_enabled = external_memory_win32;
    device->external_semaphore_win32_enabled = external_semaphore_win32;
    device->host_memory_type = physical_win32_texture(physical) ? 1u : 0u;
#endif
    device->timeline_semaphore_enabled = timeline_extension_enabled && timeline_feature_enabled;
    device->device_memory_requirements_fixture_enabled =
        memory_requirements2_enabled && maintenance1_enabled;
    device->descriptor_update_template_enabled = descriptor_update_template_enabled;
    device->push_descriptor_enabled = push_descriptor_enabled;
    device->host_query_reset_enabled = host_query_reset_enabled;
    device->debug_marker_enabled = debug_marker_enabled;
    device->validation_cache_enabled = validation_cache_enabled;
    device->synchronization2_enabled = synchronization2_enabled;
    device->synchronization2_feature = synchronization2_feature_requested;
    device->pipeline_feedback_enabled = pipeline_feedback_enabled;
    device->private_data_enabled = private_data_enabled;
    device->deferred_host_operations_enabled = deferred_host_operations_enabled;
    device->memory_priority_feature = memory_priority_feature_requested;
    device->pageable_memory_extension_enabled = pageable_memory_enabled;
    device->buffer_marker_enabled = buffer_marker_enabled;
    device->calibrated_ext_enabled = calibrated_ext_enabled;
    device->calibrated_khr_enabled = calibrated_khr_enabled;
#ifdef OSVGPU_RECORDING_FIXTURE
    device->profile_extensions = profile_extensions;
    device->api_version = device_api;
    device->features = features;
    // The fixture's versions follow the instance, and its
    // VK_EXT_extended_dynamic_state brings the dynamic setters with it.
    device->dynamic_state_groups = dynamic_state_groups_for(device_api,
        (profile_extensions & OSVGPU_EXT_EXTENDED_DYNAMIC_STATE) != 0, false, false);
#endif
    device->draw_extensions = draw_extensions;
    device->draw_features = draw_requested;
    device->introspection = introspection;
#ifdef OSVGPU_GDI_PRESENT
    device->swapchain_enabled = swapchain_enabled;
#endif
    if (allocator) device->allocator = *allocator;
    if (!retain_transfer_module()) {
        osvgpu_icd_debug("create_device: module pin failed", GetLastError());
        destroy_device(device, allocator);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    D3DKMT_CREATECONTEXT context{};
    const NTSTATUS status = osvgpu_open_wddm_transfer_queue(physical->luid,
        transfer->backend, context, transfer_calls());
    if (status != STATUS_SUCCESS) {
        osvgpu_icd_debug("create_device: transfer queue NTSTATUS", static_cast<unsigned long>(status));
        destroy_device(device, allocator);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (calibrated_ext_enabled || calibrated_khr_enabled) {
        const VkResult result = create_report_page(device, &device->calibration_report);
        if (result != VK_SUCCESS) {
            destroy_device(device, allocator);
            return result;
        }
    }
    // Last, so that a failure here takes the ordinary destroy path.
    if (private_data_enabled &&
        !reserve_private_data_slots(device, private_data_slots_requested)) {
        destroy_device(device, allocator);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
#ifndef OSVGPU_TIMELINE_SYNCHRONOUS_FIXTURE
    if (device->timeline_semaphore_enabled) {
        device->timeline_worker = CreateThread(nullptr, 0, timeline_worker_main, device, 0, nullptr);
        if (!device->timeline_worker) {
            destroy_device(device, allocator);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
#endif
    *out = device;
#else
    (void)physical; (void)info; (void)allocator;
#endif
    if (*out) return VK_SUCCESS;
    return VK_ERROR_INITIALIZATION_FAILED;
}

// These wrappers preserve caller-owned sType/pNext chains. There are no
// qualified devices yet, so no device-specific extension structures apply.
static VKAPI_ATTR void VKAPI_CALL get_features2(VkPhysicalDevice device, VkPhysicalDeviceFeatures2 *out)
{
    get_features(device, &out->features);
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (owns_physical(device) && skip_create_info_chain(out->pNext))
        for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain; chain = chain->pNext)
            if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES) {
                auto &features = *reinterpret_cast<VkPhysicalDeviceMultiviewFeatures *>(chain);
                features.multiview = physical_multiview_supported(device);
                features.multiviewGeometryShader = VK_FALSE;
                features.multiviewTessellationShader = VK_FALSE;
            }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
    if (owns_physical(device) && skip_create_info_chain(out->pNext))
        for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain; chain = chain->pNext)
            if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES)
                reinterpret_cast<VkPhysicalDeviceDynamicRenderingFeatures *>(chain)->dynamicRendering =
                    physical_depth_stencil_resolve_supported(device);
#endif
#ifndef OSVGPU_RECORDING_FIXTURE
    if (owns_physical(device) && osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
        skip_create_info_chain(out->pNext))
        report_unsupported_core11_features(out->pNext);
#endif
#ifdef _WIN32
    if (owns_physical(device)) {
        fill_host_object_features(out->pNext);
        fill_memory_priority_features(out->pNext);
        if (skip_create_info_chain(out->pNext)) {
            osvgpu_fill_draw_features(device, out->pNext);
            for (auto *node = static_cast<VkBaseOutStructure *>(out->pNext); node;
                 node = node->pNext) {
                if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT) {
                    auto &feature = *reinterpret_cast<VkPhysicalDeviceDepthClipControlFeaturesEXT *>(node);
                    feature.depthClipControl = physical_depth_clip_control(device) ? VK_TRUE : VK_FALSE;
                } else if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT) {
                    auto &feature = *reinterpret_cast<VkPhysicalDeviceDepthClipEnableFeaturesEXT *>(node);
                    feature.depthClipEnable = physical_depth_clip_enable(device) ? VK_TRUE : VK_FALSE;
                } else if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT) {
                    auto &feature = *reinterpret_cast<VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT *>(node);
                    feature.primitiveTopologyListRestart = physical_list_restart(device) ? VK_TRUE : VK_FALSE;
                    feature.primitiveTopologyPatchListRestart = VK_FALSE;
                } else if (node->sType ==
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GLOBAL_PRIORITY_QUERY_FEATURES_KHR) {
                    reinterpret_cast<VkPhysicalDeviceGlobalPriorityQueryFeaturesKHR *>(node)->
                        globalPriorityQuery = VK_TRUE;
                } else if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_KHR)
                    reinterpret_cast<VkPhysicalDeviceIndexTypeUint8FeaturesKHR *>(node)->
                        indexTypeUint8 = physical_index_type_uint8(device) ? VK_TRUE : VK_FALSE;
            }
        }
    }
#endif
    get_introspection_features(device, out->pNext);
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
    raster_report_features(device, out->pNext);
    output_report_features(device, out->pNext);
#endif
#ifdef _WIN32
    if (owns_physical(device) && skip_create_info_chain(out->pNext))
        fill_restriction_features(device, out->pNext);
    if (owns_physical(device) && skip_create_info_chain(out->pNext))
        report_host_query_reset_features(device, out->pNext);
#ifndef OSVGPU_RECORDING_FIXTURE
    if (owns_physical(device) && skip_create_info_chain(out->pNext))
        report_synchronization2_features(device, out->pNext);
#endif
#endif
    for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
         chain = chain->pNext)
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT &&
            physical_host_image_copy_supported(device))
            reinterpret_cast<VkPhysicalDeviceHostImageCopyFeaturesEXT *>(chain)->hostImageCopy =
                VK_TRUE;
#ifdef _WIN32
    for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
         chain = chain->pNext) {
#ifdef OSVGPU_RECORDING_FIXTURE
        if (const auto *layout = osvgpu_profile_feature_struct(chain->sType)) {
            osvgpu_profile_write_features(chain, *layout, osvgpu_profile_offered);
            continue;
        }
#endif
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
            auto *timeline = reinterpret_cast<VkPhysicalDeviceTimelineSemaphoreFeatures *>(chain);
#ifdef OSVGPU_WDDM_FIXTURE
            timeline->timelineSemaphore = owns_physical(device) ? VK_TRUE : VK_FALSE;
#else
            timeline->timelineSemaphore = owns_physical(device) && device->instance->properties2_enabled
                ? VK_TRUE : VK_FALSE;
#endif
        }
    }
#endif
}

static void get_unsupported_external_memory_properties(
    VkExternalMemoryHandleTypeFlagBits handle_type, VkExternalMemoryProperties *out)
{
    out->externalMemoryFeatures = 0;
    out->exportFromImportedHandleTypes = 0;
    // The Vulkan contract requires the queried memory handle type in this
    // compatibility mask even when no import/export feature is supported.
    out->compatibleHandleTypes = static_cast<VkExternalMemoryHandleTypeFlags>(handle_type);
}

static VKAPI_ATTR void VKAPI_CALL get_external_buffer_properties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalBufferInfo *info,
    VkExternalBufferProperties *out)
{
    (void)physical;
    get_unsupported_external_memory_properties(info->handleType,
        &out->externalMemoryProperties);
}

static VKAPI_ATTR void VKAPI_CALL get_external_fence_properties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalFenceInfo *,
    VkExternalFenceProperties *out)
{
    (void)physical;
    out->exportFromImportedHandleTypes = 0;
    out->compatibleHandleTypes = 0;
    out->externalFenceFeatures = 0;
}

static VKAPI_ATTR void VKAPI_CALL get_external_semaphore_properties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalSemaphoreInfo *info,
    VkExternalSemaphoreProperties *out)
{
    (void)physical;
    (void)info;
    out->exportFromImportedHandleTypes = 0;
    out->compatibleHandleTypes = 0;
    out->externalSemaphoreFeatures = 0;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (!physical_win32_fence(physical) ||
        !info || info->handleType != win32_fence_type)
        return;
    for (auto *chain = static_cast<const VkBaseInStructure *>(info->pNext); chain; chain = chain->pNext) {
        if (chain->sType != VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) continue;
        const auto &type = reinterpret_cast<const VkSemaphoreTypeCreateInfo &>(*chain);
        if (type.semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE) {
            out->exportFromImportedHandleTypes = win32_fence_type;
            out->compatibleHandleTypes = win32_fence_type;
            out->externalSemaphoreFeatures = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT |
                VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        }
        break;
    }
#endif
}

#if defined(OSVGPU_WDDM_FIXTURE)
extern "C" ICD_EXPORT VkResult WINAPI osvgpu_vulkan_test_enable_external_capabilities(
    VkInstance instance, VkPhysicalDevice physical)
{
    if (!instance || !owns_physical(physical) || physical->instance != instance ||
        !physical->stable_identity_valid)
        return VK_ERROR_INITIALIZATION_FAILED;
    instance->external_memory_capabilities_enabled = true;
    instance->external_fence_capabilities_enabled = true;
    instance->external_semaphore_capabilities_enabled = true;
    return VK_SUCCESS;
}
#endif

static VKAPI_ATTR void VKAPI_CALL get_properties2(VkPhysicalDevice device, VkPhysicalDeviceProperties2 *out)
{
    get_properties(device, &out->properties);
    if (!owns_physical(device)) return;
    get_introspection_properties(out->pNext);
    for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
         chain = chain->pNext) {
        if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
            chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_PROPERTIES) {
            reinterpret_cast<VkPhysicalDeviceProtectedMemoryProperties *>(chain)->protectedNoFault =
                VK_FALSE;
            continue;
        }
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES) {
            auto &properties = *reinterpret_cast<VkPhysicalDeviceMultiviewProperties *>(chain);
            const bool supported = physical_multiview_supported(device);
            properties.maxMultiviewViewCount = supported ? osvgpu_color_attachment_layers : 0;
            properties.maxMultiviewInstanceIndex = supported ? osvgpu_multiview_instance_limit : 0;
            continue;
        }
#endif
#ifdef _WIN32
        if ((osvgpu_device_api_version >= VK_API_VERSION_1_1
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
                || physical_maintenance2_supported(device)
#endif
            ) && chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES) {
            reinterpret_cast<VkPhysicalDevicePointClippingProperties *>(chain)
                ->pointClippingBehavior = VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES;
            continue;
        }
        if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
            chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) {
            bool supported = false;
            physical_shader_queue_flags(device, false, false, false, false, false, false,
                false, false, nullptr, 0, false, false, &supported);
            auto &subgroup = reinterpret_cast<VkPhysicalDeviceSubgroupProperties &>(*chain);
            subgroup.subgroupSize = supported ? OSVGPU_COMPUTE_SUBGROUP_LOCAL_X : 0;
            subgroup.supportedStages = supported ? VK_SHADER_STAGE_COMPUTE_BIT : 0;
            subgroup.supportedOperations = supported ? VK_SUBGROUP_FEATURE_BASIC_BIT : 0;
            subgroup.quadOperationsInAllStages = VK_FALSE;
            continue;
        }
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES) {
            auto &resolve = *reinterpret_cast<VkPhysicalDeviceDepthStencilResolveProperties *>(chain);
            const bool supported = physical_depth_stencil_resolve_supported(device);
            resolve.supportedDepthResolveModes = supported ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE;
            resolve.supportedStencilResolveModes = resolve.supportedDepthResolveModes;
            resolve.independentResolveNone = resolve.independentResolve = VK_FALSE;
            continue;
        }
#endif
        if (osvgpu_draw_property_query(device, chain)) continue;
#ifdef _WIN32
        output_report_property(device, chain); // vulkan/output_state.inc
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES &&
            device->instance->properties2_enabled) {
            auto *timeline = reinterpret_cast<VkPhysicalDeviceTimelineSemaphoreProperties *>(chain);
            timeline->maxTimelineSemaphoreValueDifference = UINT64_MAX;
            continue;
        }
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT &&
            device->has_pci_address && device->instance->properties2_enabled) {
            auto *pci = reinterpret_cast<VkPhysicalDevicePCIBusInfoPropertiesEXT *>(chain);
            pci->pciDomain = device->pci_domain;
            pci->pciBus = device->pci_address.BusNumber;
            pci->pciDevice = device->pci_address.DeviceNumber;
            pci->pciFunction = device->pci_address.FunctionNumber;
            continue;
        }
#endif
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES) {
            auto *maintenance = reinterpret_cast<VkPhysicalDeviceMaintenance3Properties *>(chain);
            maintenance->maxPerSetDescriptors = 1024;
            maintenance->maxMemoryAllocationSize = osvgpu_memory_heap_bytes;
            continue;
        }
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES
#ifndef OSVGPU_RECORDING_FIXTURE
            && physical_push_descriptor_supported(device)
#endif
            ) {
            reinterpret_cast<VkPhysicalDevicePushDescriptorProperties *>(chain)
                ->maxPushDescriptors = osvgpu_max_push_descriptors;
            continue;
        }
#ifdef _WIN32
        if (fill_restriction_properties(device, chain)) continue;
#endif
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES) {
            auto *host_copy = reinterpret_cast<VkPhysicalDeviceHostImageCopyProperties *>(chain);
            if (physical_host_image_copy_supported(device)) {
                host_copy_properties(host_copy);
                continue;
            }
            static constexpr VkImageLayout copy_src_layouts[] = {
                VK_IMAGE_LAYOUT_GENERAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            };
            static constexpr VkImageLayout copy_dst_layouts[] = {
                VK_IMAGE_LAYOUT_GENERAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            };
            const uint32_t src_capacity = host_copy->copySrcLayoutCount;
            const uint32_t dst_capacity = host_copy->copyDstLayoutCount;
            host_copy->copySrcLayoutCount = static_cast<uint32_t>(sizeof(copy_src_layouts) / sizeof(copy_src_layouts[0]));
            host_copy->copyDstLayoutCount = static_cast<uint32_t>(sizeof(copy_dst_layouts) / sizeof(copy_dst_layouts[0]));
            if (host_copy->pCopySrcLayouts) {
                const uint32_t written = src_capacity < host_copy->copySrcLayoutCount ? src_capacity : host_copy->copySrcLayoutCount;
                std::memcpy(host_copy->pCopySrcLayouts, copy_src_layouts, written * sizeof(copy_src_layouts[0]));
                host_copy->copySrcLayoutCount = written;
            }
            if (host_copy->pCopyDstLayouts) {
                const uint32_t written = dst_capacity < host_copy->copyDstLayoutCount ? dst_capacity : host_copy->copyDstLayoutCount;
                std::memcpy(host_copy->pCopyDstLayouts, copy_dst_layouts, written * sizeof(copy_dst_layouts[0]));
                host_copy->copyDstLayoutCount = written;
            }
            // No optimal-tiled host-copy layout has been qualified, so keep the UUID zero.
            std::memset(host_copy->optimalTilingLayoutUUID, 0, VK_UUID_SIZE);
            host_copy->identicalMemoryTypeRequirements = VK_TRUE;
            continue;
        }
        if (chain->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES) continue;
        auto *identity = reinterpret_cast<VkPhysicalDeviceIDProperties *>(chain);
        if (device->stable_identity_valid) {
            std::memcpy(identity->deviceUUID, device->device_uuid, VK_UUID_SIZE);
            std::memcpy(identity->driverUUID, device->driver_uuid, VK_UUID_SIZE);
        }
#ifdef _WIN32
        std::memcpy(identity->deviceLUID, &device->luid, sizeof(identity->deviceLUID));
        identity->deviceNodeMask = 1;
        identity->deviceLUIDValid = VK_TRUE;
#endif
    }
}

#if defined(OSVGPU_WDDM_FIXTURE)
// Fixture-only access validates identity-chain handling without making the
// gated Vulkan extension or command visible to applications.
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_test_get_properties2(
    VkPhysicalDevice device, VkPhysicalDeviceProperties2 *out)
{ get_properties2(device, out); }
#endif

static VKAPI_ATTR void VKAPI_CALL get_format_properties2(
    VkPhysicalDevice device, VkFormat format, VkFormatProperties2 *out)
{
    get_format_properties(device, format, &out->formatProperties);
    for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
         chain = chain->pNext) {
        if (chain->sType != VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) continue;
        auto *properties3 = reinterpret_cast<VkFormatProperties3 *>(chain);
        properties3->linearTilingFeatures = out->formatProperties.linearTilingFeatures;
        properties3->optimalTilingFeatures = out->formatProperties.optimalTilingFeatures;
        properties3->bufferFeatures = out->formatProperties.bufferFeatures;
        if (linear_texel_bytes(format) && physical_host_image_copy_supported(device))
            properties3->linearTilingFeatures |= VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT;
#if defined(OSVGPU_WDDM_FIXTURE)
        if (owns_physical(device) && format == VK_FORMAT_R8_UNORM) {
            properties3->linearTilingFeatures |= VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT;
        }
#endif
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL get_image_format_properties2(
    VkPhysicalDevice device, const VkPhysicalDeviceImageFormatInfo2 *info,
    VkImageFormatProperties2 *out)
{
    for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
         chain = chain->pNext) {
        if (chain->sType != VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY) continue;
        auto *performance = reinterpret_cast<VkHostImageCopyDevicePerformanceQuery *>(chain);
        performance->optimalDeviceAccess = VK_FALSE;
        performance->identicalMemoryLayout = VK_FALSE;
    }
    const VkPhysicalDeviceExternalImageFormatInfo *external_info = nullptr;
    for (auto *chain = static_cast<const VkBaseInStructure *>(info->pNext); chain;
         chain = chain->pNext) {
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO) {
            external_info = reinterpret_cast<const VkPhysicalDeviceExternalImageFormatInfo *>(chain);
            break;
        }
    }
    if (external_info && external_info->handleType != 0) {
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
        if (external_info->handleType == win32_texture_type && physical_win32_texture(device) &&
            win32_texture_shape(info->format, info->type, info->tiling, info->usage, info->flags)) {
            const auto result = get_image_format_properties(device, info->format, info->type,
                info->tiling, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, info->flags, &out->imageFormatProperties);
            if (result != VK_SUCCESS) return result;
            auto &limits = out->imageFormatProperties;
            const auto max_extent = graphics_max_extent(physical_graphics_enabled(device, false, true));
            limits.maxExtent = {max_extent.width, max_extent.height, 1};
            limits.maxArrayLayers = limits.maxMipLevels = 1;
            limits.maxResourceSize = osvgpu_wddm_rgba8_attachment_layout(
                max_extent.width, max_extent.height).bytes;
            for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain; chain = chain->pNext) {
                if (chain->sType != VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES) continue;
                auto &properties = reinterpret_cast<VkExternalImageFormatProperties &>(*chain).externalMemoryProperties;
                properties.externalMemoryFeatures = VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT |
                    VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
                properties.exportFromImportedHandleTypes = win32_texture_type;
                properties.compatibleHandleTypes = win32_texture_type;
            }
            return VK_SUCCESS;
        }
#endif
        for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
             chain = chain->pNext) {
            if (chain->sType == VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES) {
                auto *external_out = reinterpret_cast<VkExternalImageFormatProperties *>(chain);
                get_unsupported_external_memory_properties(external_info->handleType,
                    &external_out->externalMemoryProperties);
                break;
            }
        }
        out->imageFormatProperties = {};
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    const VkResult result = get_image_format_properties(device, info->format, info->type, info->tiling,
                                       info->usage, info->flags, &out->imageFormatProperties);
    // A linear image has the same memory layout with and without host transfer.
    if (result == VK_SUCCESS && (info->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) &&
        physical_host_image_copy_supported(device))
        for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
             chain = chain->pNext) {
            if (chain->sType != VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY) continue;
            auto *performance = reinterpret_cast<VkHostImageCopyDevicePerformanceQuery *>(chain);
            performance->optimalDeviceAccess = VK_TRUE;
            performance->identicalMemoryLayout = VK_TRUE;
        }
#if defined(OSVGPU_WDDM_FIXTURE)
    if (result == VK_SUCCESS) {
        for (auto *chain = static_cast<VkBaseOutStructure *>(out->pNext); chain;
             chain = chain->pNext) {
            if (chain->sType != VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY) continue;
            auto *performance = reinterpret_cast<VkHostImageCopyDevicePerformanceQuery *>(chain);
            const bool host_transfer = (info->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) != 0;
            const bool supported_host_image = host_transfer && info->format == VK_FORMAT_R8_UNORM &&
                info->tiling == VK_IMAGE_TILING_LINEAR &&
                (info->type == VK_IMAGE_TYPE_1D || info->type == VK_IMAGE_TYPE_2D);
            // The fixture uses the same linear backing for host and device access.
            performance->optimalDeviceAccess = VK_TRUE;
            performance->identicalMemoryLayout = supported_host_image ? VK_TRUE : VK_FALSE;
        }
    }
#endif
    return result;
}

#if defined(OSVGPU_WDDM_FIXTURE)
extern "C" ICD_EXPORT void WINAPI osvgpu_vulkan_test_get_format_properties2(
    VkPhysicalDevice device, VkFormat format, VkFormatProperties2 *out)
{ get_format_properties2(device, format, out); }
extern "C" ICD_EXPORT VkResult WINAPI osvgpu_vulkan_test_get_image_format_properties2(
    VkPhysicalDevice device, const VkPhysicalDeviceImageFormatInfo2 *info,
    VkImageFormatProperties2 *out)
{ return get_image_format_properties2(device, info, out); }
#endif

static VKAPI_ATTR void VKAPI_CALL get_queue_family_properties2(
    VkPhysicalDevice device, uint32_t *count, VkQueueFamilyProperties2 *out)
{
    if (!out) { get_queue_family_properties(device, count, nullptr); return; }
    uint32_t available = 0;
    get_queue_family_properties(device, &available, nullptr);
    const uint32_t written = *count < available ? *count : available;
    for (uint32_t i = 0; i < written; ++i) {
        uint32_t one = 1;
        get_queue_family_properties(device, &one, &out[i].queueFamilyProperties);
        if (skip_create_info_chain(out[i].pNext)) fill_queue_global_priorities(out[i].pNext);
    }
    *count = written;
}

static VKAPI_ATTR void VKAPI_CALL get_memory_properties2(
    VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties2 *out)
{
    get_memory_properties(device, &out->memoryProperties);
    write_memory_budget(out->memoryProperties, out->pNext);
}

static VKAPI_ATTR void VKAPI_CALL get_sparse_image_format_properties2(
    VkPhysicalDevice device, const VkPhysicalDeviceSparseImageFormatInfo2 *info,
    uint32_t *count, VkSparseImageFormatProperties2 *out)
{
    if (!out) {
        get_sparse_image_format_properties(device, info->format, info->type, info->samples,
                                           info->usage, info->tiling, count, nullptr);
        return;
    }
    uint32_t available = 0;
    get_sparse_image_format_properties(device, info->format, info->type, info->samples,
                                       info->usage, info->tiling, &available, nullptr);
    const uint32_t written = *count < available ? *count : available;
    for (uint32_t i = 0; i < written; ++i) {
        uint32_t one = 1;
        get_sparse_image_format_properties(device, info->format, info->type, info->samples,
                                           info->usage, info->tiling, &one, &out[i].properties);
    }
    *count = written;
}

#ifdef _WIN32
#include "vulkan/memory.inc"
#include "vulkan/transfer2.inc"
#include "vulkan/host_image_copy.inc"
#include "vulkan/recording_dispatch.inc"

static PFN_vkVoidFunction spirv_compute_proc_addr(const char *name)
{
    if (!std::strcmp(name, "vkCreateComputePipelines"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_compute_pipelines);
    if (!std::strcmp(name, "vkDestroyPipeline"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_pipeline);
    if (!std::strcmp(name, "vkCmdBindPipeline"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_bind_pipeline);
    if (!std::strcmp(name, "vkCmdBindDescriptorSets"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_bind_descriptor_sets);
    if (!std::strcmp(name, "vkCmdDispatch"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_dispatch);

    if ((osvgpu_device_api_version >= VK_API_VERSION_1_1 || fixture_dispatch_base) &&
        !std::strcmp(name, "vkCmdDispatchBase"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_dispatch_base);
    if (!std::strcmp(name, "vkCmdDispatchIndirect"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_dispatch_indirect);
    return nullptr;
}
#endif

#ifdef OSVGPU_WDDM_FIXTURE
static thread_local bool fixture_native_compute_dispatch;
#endif
#include "vulkan/debug_utils_dispatch.inc"

#ifdef _WIN32
static VKAPI_ATTR VkResult VKAPI_CALL create_unsupported_ycbcr_conversion(
    VkDevice, const VkSamplerYcbcrConversionCreateInfo *, const VkAllocationCallbacks *,
    VkSamplerYcbcrConversion *out)
{
    if (out) *out = VK_NULL_HANDLE;
    return VK_ERROR_VALIDATION_FAILED;
}

static VKAPI_ATTR void VKAPI_CALL destroy_unsupported_ycbcr_conversion(
    VkDevice, VkSamplerYcbcrConversion, const VkAllocationCallbacks *)
{
    // The disabled feature cannot produce a conversion. A null handle is valid.
}

static PFN_vkVoidFunction core11_device_proc(const char *name)
{
#define PROC(vk_name, function) \
    if (std::strcmp(name, #vk_name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(function)
    PROC(vkBindBufferMemory2, bind_buffer_memory2<true>);
    PROC(vkBindImageMemory2, bind_image_memory2<true>);
    PROC(vkGetBufferMemoryRequirements2, get_buffer_memory_requirements2<true>);
    PROC(vkGetImageMemoryRequirements2, get_image_memory_requirements2<true>);
    PROC(vkGetImageSparseMemoryRequirements2, get_image_sparse_memory_requirements2<true>);
    PROC(vkTrimCommandPool, trim_command_pool_khr);
    PROC(vkGetDeviceQueue2, get_device_queue2);
    PROC(vkCreateDescriptorUpdateTemplate, create_descriptor_update_template);
    PROC(vkDestroyDescriptorUpdateTemplate, destroy_descriptor_update_template);
    PROC(vkUpdateDescriptorSetWithTemplate, update_descriptor_set_with_template);
    PROC(vkGetDescriptorSetLayoutSupport, get_descriptor_set_layout_support);
    PROC(vkCreateSamplerYcbcrConversion, create_unsupported_ycbcr_conversion);
    PROC(vkDestroySamplerYcbcrConversion, destroy_unsupported_ycbcr_conversion);
#undef PROC
    return nullptr;
}
#endif

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc_addr(
    VkDevice device, const char *name)
{
#ifdef _WIN32
    if (!device || !name) return nullptr;
    if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
        device->physical && device->physical->instance &&
        device->physical->instance->api_version >= VK_API_VERSION_1_1)
        if (auto command = core11_device_proc(name)) return command;
#ifdef OSVGPU_GDI_PRESENT
    if (device->swapchain_enabled)
        if (auto proc = gdi_swapchain_proc(device->physical->instance, name)) return proc;
#endif
    if (!std::strcmp(name, "vkGetDeviceProcAddr"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_device_proc_addr);
    if (auto command = host_write_proc_addr(device, name)) return command;
    if (auto command = memory_priority_proc_addr(device, name)) return command;
    if (graphics_enabled(device))
        if (auto command = spirv_graphics_proc_addr(name, device->transfer->backend.spirv_indexed, attachment_work_enabled(device)))
            return command;
    if (auto command = introspection_device_proc_addr(device, name)) return command;
    if (!std::strcmp(name, "vkCmdClearDepthStencilImage"))
        return depth_clear_image_enabled(device) ?
            reinterpret_cast<PFN_vkVoidFunction>(cmd_clear_depth_stencil_image) : nullptr;
    if (compute_enabled(device))
        if (auto command = spirv_compute_proc_addr(name)) return command;
    if (debug_utils_device_enabled(device))
        if (auto command = debug_utils_device_command(name)) return command;
    if (auto command = restriction_command(name, device->fragment_restriction))
        return command;
    if (auto command = osvgpu_draw_proc(name, attachment_work_enabled(device),
            device->draw_extensions))
        return command;
    if (!std::strcmp(name, "vkDestroyDevice"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_device);
#ifndef OSVGPU_RECORDING_FIXTURE
    if (device->push_descriptor_enabled)
        if (auto command = push_descriptor_command(name,
                device->descriptor_update_template_enabled))
            return command;
#endif
    PFN_vkVoidFunction recording = nullptr;
    if (recording_device_proc(device, name, &recording)) return recording;
#ifdef OSVGPU_WDDM_FIXTURE
    if (!fixture_native_compute_dispatch && !std::strcmp(name, "vkCreateComputePipelines"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_compute_pipelines);
    if (!std::strcmp(name, "vkDestroyPipeline"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_pipeline);
#endif
    if (!std::strcmp(name, "vkGetDeviceQueue"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_device_queue);
    if (device->device_group_enabled) {
        if (!std::strcmp(name, "vkGetDeviceGroupPeerMemoryFeaturesKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(get_singleton_peer_memory_features);
        if (!std::strcmp(name, "vkCmdSetDeviceMaskKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(cmd_set_singleton_device_mask);
        if (!std::strcmp(name, "vkCmdDispatchBaseKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(cmd_dispatch_base);
    }
    // Vulkan 1.1 names resolve only on a device that reports 1.1 or later.
    if (osvgpu_device_api_version >= VK_API_VERSION_1_1) {
        if (!std::strcmp(name, "vkGetDeviceGroupPeerMemoryFeatures"))
            return reinterpret_cast<PFN_vkVoidFunction>(get_singleton_peer_memory_features);
        if (!std::strcmp(name, "vkCmdSetDeviceMask"))
            return reinterpret_cast<PFN_vkVoidFunction>(cmd_set_singleton_device_mask);
    }
    if (!std::strcmp(name, "vkGetDeviceQueue2"))
        return osvgpu_device_api_version >= VK_API_VERSION_1_1 ?
            reinterpret_cast<PFN_vkVoidFunction>(get_device_queue2) : nullptr;
    if (!std::strcmp(name, "vkCreateCommandPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_command_pool);
    if (!std::strcmp(name, "vkDestroyCommandPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_command_pool);
    if (!std::strcmp(name, "vkAllocateCommandBuffers"))
        return reinterpret_cast<PFN_vkVoidFunction>(allocate_command_buffers);
    if (!std::strcmp(name, "vkFreeCommandBuffers"))
        return reinterpret_cast<PFN_vkVoidFunction>(free_command_buffers);
    if (!std::strcmp(name, "vkResetCommandPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_command_pool);
    if (!std::strcmp(name, "vkTrimCommandPoolKHR"))
        return device->maintenance1_enabled ?
            reinterpret_cast<PFN_vkVoidFunction>(trim_command_pool_khr) : nullptr;
    if (!std::strcmp(name, "vkResetCommandBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_command_buffer);
    if (!std::strcmp(name, "vkBeginCommandBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(begin_command_buffer);
    if (!std::strcmp(name, "vkCmdCopyBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_copy_buffer);
#ifdef OSVGPU_WDDM_FIXTURE
    if (!std::strcmp(name, "vkCmdBindPipeline"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_bind_pipeline);
    if (!fixture_native_compute_dispatch && !std::strcmp(name, "vkCmdDispatch"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_dispatch);
    if (!std::strcmp(name, "vkCmdPushDescriptorSetKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_push_descriptor_set);
    if (!std::strcmp(name, "vkCmdPushDescriptorSetWithTemplateKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_push_descriptor_set_with_template);
#endif
    if (!std::strcmp(name, "vkCmdBindDescriptorSets"))
#ifdef OSVGPU_WDDM_FIXTURE
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_bind_descriptor_sets);
#else
        return device->transfer && device->transfer->backend.spirv_graphics_uniform ?
            reinterpret_cast<PFN_vkVoidFunction>(cmd_bind_descriptor_sets) : nullptr;
#endif
    if (!std::strcmp(name, "vkCmdCopyBufferToImage"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_copy_buffer_to_image);
    if (!std::strcmp(name, "vkCmdCopyImageToBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_copy_image_to_buffer);
    if (!std::strcmp(name, "vkCmdCopyImage"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_copy_image);
    if (!std::strcmp(name, "vkCmdUpdateBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_update_buffer);
    if (!std::strcmp(name, "vkCmdFillBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_fill_buffer);
    if (auto command = raster_device_proc(device, name))
        return command;
    if (auto command = output_device_proc(device, name))
        return command;
    if (auto command = dynamic_state_proc(name, device->dynamic_state_groups))
        return command;
    if (!std::strcmp(name, "vkCmdPipelineBarrier"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_pipeline_barrier);
    if (!std::strcmp(name, "vkCmdExecuteCommands"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_execute_commands);
    if (!std::strcmp(name, "vkEndCommandBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(end_command_buffer);
    if (!std::strcmp(name, "vkQueueWaitIdle"))
        return reinterpret_cast<PFN_vkVoidFunction>(queue_wait_idle);
    if (!std::strcmp(name, "vkDeviceWaitIdle"))
        return reinterpret_cast<PFN_vkVoidFunction>(device_wait_idle);
    if (!std::strcmp(name, "vkCreateBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_buffer);
    if (!std::strcmp(name, "vkCreateDescriptorSetLayout"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_descriptor_set_layout);
    if (!std::strcmp(name, "vkGetDescriptorSetLayoutSupportKHR"))
        return device->maintenance3_enabled ?
            reinterpret_cast<PFN_vkVoidFunction>(get_descriptor_set_layout_support) : nullptr;
    if (!std::strcmp(name, "vkDestroyDescriptorSetLayout"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_descriptor_set_layout);
    if (!std::strcmp(name, "vkCreatePipelineLayout"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_pipeline_layout);
    if (!std::strcmp(name, "vkDestroyPipelineLayout"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_pipeline_layout);
    if (!std::strcmp(name, "vkCreateDescriptorPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_descriptor_pool);
    if (!std::strcmp(name, "vkDestroyDescriptorPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_descriptor_pool);
    if (!std::strcmp(name, "vkResetDescriptorPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_descriptor_pool);
    if (!std::strcmp(name, "vkAllocateDescriptorSets"))
        return reinterpret_cast<PFN_vkVoidFunction>(allocate_descriptor_sets);
    if (!std::strcmp(name, "vkFreeDescriptorSets"))
        return reinterpret_cast<PFN_vkVoidFunction>(free_descriptor_sets);
    if (!std::strcmp(name, "vkUpdateDescriptorSets"))
        return reinterpret_cast<PFN_vkVoidFunction>(update_descriptor_sets);
    if (device->descriptor_update_template_enabled) {
        if (!std::strcmp(name, "vkCreateDescriptorUpdateTemplateKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(create_descriptor_update_template);
        if (!std::strcmp(name, "vkDestroyDescriptorUpdateTemplateKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(destroy_descriptor_update_template);
        if (!std::strcmp(name, "vkUpdateDescriptorSetWithTemplateKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(update_descriptor_set_with_template);
    }
    if (!std::strcmp(name, "vkCreateImage"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_image);
    if (!std::strcmp(name, "vkDestroyImage"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_image);
    if (!std::strcmp(name, "vkCreateImageView"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_image_view);
    if (!std::strcmp(name, "vkDestroyImageView"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_image_view);
    if (!std::strcmp(name, "vkGetImageMemoryRequirements"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_image_memory_requirements);
#ifdef OSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE
    if (!std::strcmp(name, "vkGetDeviceBufferMemoryRequirements"))
        return device->device_memory_requirements_fixture_enabled ?
            reinterpret_cast<PFN_vkVoidFunction>(get_device_buffer_memory_requirements) : nullptr;
    if (!std::strcmp(name, "vkGetDeviceBufferMemoryRequirementsKHR"))
        return device->device_memory_requirements_fixture_enabled ?
            reinterpret_cast<PFN_vkVoidFunction>(get_device_buffer_memory_requirements) : nullptr;
    if (!std::strcmp(name, "vkGetDeviceImageMemoryRequirements"))
        return device->device_memory_requirements_fixture_enabled ?
            reinterpret_cast<PFN_vkVoidFunction>(get_device_image_memory_requirements) : nullptr;
    if (!std::strcmp(name, "vkGetDeviceImageMemoryRequirementsKHR"))
        return device->device_memory_requirements_fixture_enabled ?
            reinterpret_cast<PFN_vkVoidFunction>(get_device_image_memory_requirements) : nullptr;
#endif
    if (!std::strcmp(name, "vkBindImageMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(bind_image_memory);
    if (!std::strcmp(name, "vkGetBufferMemoryRequirements2KHR"))
        return device->memory_requirements2_enabled ? reinterpret_cast<PFN_vkVoidFunction>(get_buffer_memory_requirements2<>) : nullptr;
    if (!std::strcmp(name, "vkGetImageMemoryRequirements2KHR"))
        return device->memory_requirements2_enabled ? reinterpret_cast<PFN_vkVoidFunction>(get_image_memory_requirements2<>) : nullptr;
    if (!std::strcmp(name, "vkBindBufferMemory2KHR"))
        return device->bind_memory2_enabled ? reinterpret_cast<PFN_vkVoidFunction>(bind_buffer_memory2<>) : nullptr;
    if (!std::strcmp(name, "vkBindImageMemory2KHR"))
        return device->bind_memory2_enabled ? reinterpret_cast<PFN_vkVoidFunction>(bind_image_memory2<>) : nullptr;
    if (!std::strcmp(name, "vkGetImageSparseMemoryRequirements2KHR"))
        return device->memory_requirements2_enabled ? reinterpret_cast<PFN_vkVoidFunction>(get_image_sparse_memory_requirements2<>) : nullptr;
    if (!std::strcmp(name, "vkGetImageSparseMemoryRequirements"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_image_sparse_memory_requirements);
    if (!std::strcmp(name, "vkGetImageSubresourceLayout"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_image_subresource_layout);
    if (!std::strcmp(name, "vkDestroyBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_buffer);
    if (!std::strcmp(name, "vkGetBufferMemoryRequirements"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_buffer_memory_requirements);
    if (!std::strcmp(name, "vkAllocateMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(allocate_memory);
    if (!std::strcmp(name, "vkFreeMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(free_memory);
    if (!std::strcmp(name, "vkBindBufferMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(bind_buffer_memory);
    if (!std::strcmp(name, "vkMapMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(map_memory);
    if (!std::strcmp(name, "vkUnmapMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(unmap_memory);
    if (!std::strcmp(name, "vkFlushMappedMemoryRanges"))
        return reinterpret_cast<PFN_vkVoidFunction>(flush_mapped_ranges);
    if (!std::strcmp(name, "vkInvalidateMappedMemoryRanges"))
        return reinterpret_cast<PFN_vkVoidFunction>(invalidate_mapped_ranges);
    if (!std::strcmp(name, "vkQueueSubmit"))
        return reinterpret_cast<PFN_vkVoidFunction>(queue_submit);
    if (!std::strcmp(name, "vkCreateFence"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_fence);
    if (!std::strcmp(name, "vkDestroyFence"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_fence);
    if (!std::strcmp(name, "vkGetFenceStatus"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_fence_status);
    if (!std::strcmp(name, "vkResetFences"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_fences);
    if (!std::strcmp(name, "vkWaitForFences"))
        return reinterpret_cast<PFN_vkVoidFunction>(wait_for_fences);
    if (!std::strcmp(name, "vkCreateSemaphore"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_semaphore);
    if (!std::strcmp(name, "vkDestroySemaphore"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_semaphore);
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (device->external_memory_win32_enabled) {
        if (!std::strcmp(name, "vkGetMemoryWin32HandleKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(get_memory_win32);
        if (!std::strcmp(name, "vkGetMemoryWin32HandlePropertiesKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(get_memory_win32_properties);
    }
    if (device->external_semaphore_win32_enabled) {
        if (!std::strcmp(name, "vkImportSemaphoreWin32HandleKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(import_semaphore_win32);
        if (!std::strcmp(name, "vkGetSemaphoreWin32HandleKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(get_semaphore_win32);
    }
#endif
    if (device->timeline_semaphore_extension_enabled) {
        if (!std::strcmp(name, "vkGetSemaphoreCounterValueKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(get_semaphore_counter_value);
        if (!std::strcmp(name, "vkSignalSemaphoreKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(signal_semaphore);
        if (!std::strcmp(name, "vkWaitSemaphoresKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(wait_semaphores);
    }
    if (!std::strcmp(name, "vkCreateShaderModule"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_shader_module);
    if (!std::strcmp(name, "vkCreateSampler"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_sampler);
    if (!std::strcmp(name, "vkDestroySampler"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_sampler);
    if (!std::strcmp(name, "vkCreateBufferView"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_buffer_view);
    if (!std::strcmp(name, "vkDestroyBufferView"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_buffer_view);
    if (!std::strcmp(name, "vkDestroyShaderModule"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_shader_module);
    if (!std::strcmp(name, "vkCreateEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_event);
    if (!std::strcmp(name, "vkDestroyEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_event);
    if (!std::strcmp(name, "vkCreatePipelineCache"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_pipeline_cache);
    if (!std::strcmp(name, "vkDestroyPipelineCache"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_pipeline_cache);
    if (!std::strcmp(name, "vkGetPipelineCacheData"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_pipeline_cache_data);
    if (!std::strcmp(name, "vkMergePipelineCaches"))
        return reinterpret_cast<PFN_vkVoidFunction>(merge_pipeline_caches);
    if (!std::strcmp(name, "vkGetEventStatus"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_event_status);
    if (!std::strcmp(name, "vkSetEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(set_event);
    if (!std::strcmp(name, "vkResetEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_event);
    if (auto command = render_object_proc_addr(name))
        return command;
    if (auto proc = osvgpu_memory_device_proc(device, name)) return proc;
    if (auto command = host_object_proc_addr(device, name))
        return command;
    if (auto proc = osvgpu_transfer2_device_proc(device, name)) return proc;
    if (auto proc = calibrated_timestamps_command(name, device->calibrated_ext_enabled,
            device->calibrated_khr_enabled)) return proc;
    if (auto proc = osvgpu_host_image_copy_device_proc(device, name)) return proc;
    if (auto proc = host_query_reset_device_proc(device, name)) return proc;
    if (auto proc = debug_marker_proc(name, device, false)) return proc;
    if (auto proc = validation_cache_proc(name, device)) return proc;
    if (auto proc = synchronization2_device_proc(device, name)) return proc;
#else
    (void)device; (void)name;
#endif
    return nullptr;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" PFN_vkVoidFunction osvgpu_vulkan_fixture_native_compute_proc_addr(
    VkDevice device, const char *name)
{
    fixture_native_compute_dispatch = true;
    const auto proc = get_device_proc_addr(device, name);
    fixture_native_compute_dispatch = false;
    return proc;
}

static bool fixture_compute_recording(VkDevice device, VkPipeline pipeline)
{
    auto fail = [](const char *where) { fprintf(stderr, "compute recording fixture: %s\n", where); return false; };
    auto bind = reinterpret_cast<PFN_vkCmdBindPipeline>(
        get_device_proc_addr(device, "vkCmdBindPipeline"));
    auto dispatch = reinterpret_cast<PFN_vkCmdDispatch>(
        get_device_proc_addr(device, "vkCmdDispatch"));
    auto reset = reinterpret_cast<PFN_vkResetCommandBuffer>(
        get_device_proc_addr(device, "vkResetCommandBuffer"));
    if (!bind || !dispatch || !reset ||
        !get_device_proc_addr(device, "vkCreateComputePipelines") ||
        !get_device_proc_addr(device, "vkDestroyPipeline")) return fail("public proc gate");
    VkCommandPool_T pool{};
    pool.owner = device;
    pool.live = true;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandBuffer_T buffer{};
    buffer.owner = device;
    buffer.pool = &pool;
    buffer.live = true;
    pool.buffers = &buffer;
    AcquireSRWLockExclusive(&device->command_pool_lock);
    device->command_pools = &pool;
    ReleaseSRWLockExclusive(&device->command_pool_lock);
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (begin_command_buffer(&buffer, &begin_info) != VK_SUCCESS)
        return fail("begin command buffer");

    dispatch(&buffer, 1, 1, 1);
    if (!buffer.bad_command || buffer.commands) return fail("dispatch without pipeline");
    if (reset(&buffer, 0) != VK_SUCCESS) return fail("reset after no-pipeline rejection");
    if (begin_command_buffer(&buffer, &begin_info) != VK_SUCCESS)
        return fail("restart after no-pipeline rejection");
    bind(&buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    if (!buffer.bad_command || buffer.commands) return fail("graphics bind rejection");
    if (reset(&buffer, 0) != VK_SUCCESS) return fail("reset after bind-point rejection");
    if (begin_command_buffer(&buffer, &begin_info) != VK_SUCCESS)
        return fail("restart after bind-point rejection");

    osvgpu_vulkan_fixture_fail_command_record_allocation_after(0);
    bind(&buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    osvgpu_vulkan_fixture_fail_command_record_allocation_after(-1);
    if (!buffer.bad_command || buffer.recording_error != VK_ERROR_OUT_OF_HOST_MEMORY ||
        buffer.commands || pipeline->recording_refs) return fail("bind allocation rollback");
    if (reset(&buffer, 0) != VK_SUCCESS) return fail("reset after allocation rollback");
    if (begin_command_buffer(&buffer, &begin_info) != VK_SUCCESS)
        return fail("restart after allocation rollback");

    bind(&buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    osvgpu_vulkan_fixture_fail_command_record_allocation_after(0);
    dispatch(&buffer, 2, 3, 4);
    osvgpu_vulkan_fixture_fail_command_record_allocation_after(-1);
    if (!buffer.bad_command || buffer.recording_error != VK_ERROR_OUT_OF_HOST_MEMORY ||
        !buffer.commands || buffer.commands->next || pipeline->recording_refs != 1)
        return fail("dispatch allocation rollback");
    if (reset(&buffer, 0) != VK_SUCCESS || pipeline->recording_refs)
        return fail("dispatch rollback reference release");
    if (begin_command_buffer(&buffer, &begin_info) != VK_SUCCESS)
        return fail("restart after dispatch allocation rollback");

    bind(&buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    dispatch(&buffer, 2, 3, 4);
    if (buffer.bad_command || !buffer.commands || !buffer.commands->next ||
        buffer.commands->next->next ||
        buffer.commands->type != osvgpu_recorded_command_type::bind_pipeline ||
        buffer.commands->pipeline != pipeline ||
        buffer.commands->next->type != osvgpu_recorded_command_type::dispatch ||
        buffer.commands->next->pipeline != pipeline ||
        buffer.commands->next->dispatch_x != 2 || buffer.commands->next->dispatch_y != 3 ||
        buffer.commands->next->dispatch_z != 4 || pipeline->recording_refs != 1)
        return fail("bind and dispatch recording");
    // Exercise the real submission validator without reaching a transport.
    buffer.state = osvgpu_command_state::executable;
    VkQueue_T queue{};
    queue.owner = device;
    VkCommandBuffer submitted = &buffer;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &submitted;
    if (queue_submit(&queue, 1, &submit, VK_NULL_HANDLE) != VK_ERROR_INITIALIZATION_FAILED)
        return fail("bind submission rejection");
    VkRecordedCommand *bind_command = buffer.commands;
    buffer.commands = bind_command->next;
    const VkResult dispatch_submit = queue_submit(&queue, 1, &submit, VK_NULL_HANDLE);
    buffer.commands = bind_command;
    if (dispatch_submit != VK_ERROR_INITIALIZATION_FAILED)
        return fail("dispatch submission rejection");
    buffer.state = osvgpu_command_state::recording;
    dispatch(&buffer, 0, 1, 1);
    if (!buffer.commands->next->next ||
        buffer.commands->next->next->type != osvgpu_recorded_command_type::dispatch ||
        buffer.commands->next->next->dispatch_x != 0) return fail("zero-count dispatch recording");
    dispatch(&buffer, 65536, 1, 1);
    if (!buffer.bad_command || !buffer.commands->next->next ||
        buffer.commands->next->next->next) return fail("dimension rejection");

    destroy_pipeline(device, pipeline, nullptr);
    if (!pipeline->destroy_requested || find_pipeline(device, pipeline) != pipeline)
        return fail("deferred pipeline destruction");
    if (reset(&buffer, 0) != VK_SUCCESS) return fail("reset lifetime release");
    if (find_pipeline(device, pipeline)) return fail("reset lifetime release");
    if (begin_command_buffer(&buffer, &begin_info) != VK_SUCCESS)
        return fail("begin after lifetime release");
    bind(&buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    if (!buffer.bad_command || buffer.commands) return fail("stale pipeline rejection");
    if (reset(&buffer, 0) != VK_SUCCESS) return fail("reset after stale pipeline");
    AcquireSRWLockExclusive(&device->command_pool_lock);
    device->command_pools = nullptr;
    ReleaseSRWLockExclusive(&device->command_pool_lock);

    VkDevice_T other{};
    InitializeSRWLock(&other.sync_lock);
    buffer.owner = &other;
    buffer.pool = &pool;
    buffer.live = true;
    buffer.state = osvgpu_command_state::recording;
    bind(&buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    return !buffer.commands || fail("foreign command buffer ownership");
}
#endif

#include "vulkan/surface.inc"
#include "vulkan/external_memory_nv.inc"

extern "C" ICD_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *name)
{
    if (!instance || !name)
        return nullptr;
    if (auto command = wsi_physical_device_proc(instance, name))
        return command;
#define PDPROC(vk_name, function) \
    if (std::strcmp(name, #vk_name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(function)
    if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
        instance->api_version >= VK_API_VERSION_1_1) {
        PDPROC(vkGetPhysicalDeviceFeatures2, get_features2);
        PDPROC(vkGetPhysicalDeviceProperties2, get_properties2);
        PDPROC(vkGetPhysicalDeviceFormatProperties2, get_format_properties2);
        PDPROC(vkGetPhysicalDeviceImageFormatProperties2, get_image_format_properties2);
        PDPROC(vkGetPhysicalDeviceQueueFamilyProperties2, get_queue_family_properties2);
        PDPROC(vkGetPhysicalDeviceMemoryProperties2, get_memory_properties2);
        PDPROC(vkGetPhysicalDeviceSparseImageFormatProperties2,
            get_sparse_image_format_properties2);
        PDPROC(vkGetPhysicalDeviceExternalBufferProperties, get_external_buffer_properties);
        PDPROC(vkGetPhysicalDeviceExternalFenceProperties, get_external_fence_properties);
        PDPROC(vkGetPhysicalDeviceExternalSemaphoreProperties, get_external_semaphore_properties);
    }
    if (instance->properties2_enabled) {
        PDPROC(vkGetPhysicalDeviceFeatures2KHR, get_features2);
        PDPROC(vkGetPhysicalDeviceProperties2KHR, get_properties2);
        PDPROC(vkGetPhysicalDeviceFormatProperties2KHR, get_format_properties2);
        PDPROC(vkGetPhysicalDeviceImageFormatProperties2KHR, get_image_format_properties2);
        PDPROC(vkGetPhysicalDeviceQueueFamilyProperties2KHR, get_queue_family_properties2);
        PDPROC(vkGetPhysicalDeviceMemoryProperties2KHR, get_memory_properties2);
        PDPROC(vkGetPhysicalDeviceSparseImageFormatProperties2KHR, get_sparse_image_format_properties2);
    }
    if (instance->external_memory_capabilities_enabled)
        PDPROC(vkGetPhysicalDeviceExternalBufferPropertiesKHR, get_external_buffer_properties);
    if (instance->nv_external_memory_capabilities_enabled)
        PDPROC(vkGetPhysicalDeviceExternalImageFormatPropertiesNV,
            get_external_image_format_properties_nv);
    if (instance->external_fence_capabilities_enabled)
        PDPROC(vkGetPhysicalDeviceExternalFencePropertiesKHR, get_external_fence_properties);
    if (instance->external_semaphore_capabilities_enabled)
        PDPROC(vkGetPhysicalDeviceExternalSemaphorePropertiesKHR,
            get_external_semaphore_properties);
    // VK_EXT_tooling_info is a device extension. Its physical-device command is
    // eligible only after a device supporting it is enumerated and properties2 is enabled.
    if (instance->properties2_enabled &&
        instance->tooling_info_available.load(std::memory_order_acquire))
        PDPROC(vkGetPhysicalDeviceToolPropertiesEXT, get_tool_properties);
    if (auto command = calibrated_timestamps_physical_proc(instance, name))
        return command;
#undef PDPROC
    return nullptr;
}

extern "C" ICD_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (!name)
        return nullptr;

#define PROC(vk_name, function) \
    if (std::strcmp(name, #vk_name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(function)
    PROC(vk_icdGetInstanceProcAddr, vk_icdGetInstanceProcAddr);
    PROC(vk_icdNegotiateLoaderICDInterfaceVersion, vk_icdNegotiateLoaderICDInterfaceVersion);
    PROC(vk_icdGetPhysicalDeviceProcAddr, vk_icdGetPhysicalDeviceProcAddr);
#ifdef _WIN32
    PROC(vk_icdEnumerateAdapterPhysicalDevices, vk_icdEnumerateAdapterPhysicalDevices);
#endif
    PROC(vkCreateInstance, create_instance);
    PROC(vkEnumerateInstanceVersion, enumerate_instance_version);
    PROC(vkEnumerateInstanceExtensionProperties, enumerate_instance_extensions);
    PROC(vkEnumerateInstanceLayerProperties, enumerate_instance_layers);
    PROC(vkGetInstanceProcAddr, vk_icdGetInstanceProcAddr);
    if (!instance)
        return nullptr;

    if (auto command = vk_icdGetPhysicalDeviceProcAddr(instance, name))
        return command;

    PROC(vkDestroyInstance, destroy_instance);
#ifdef OSVGPU_GDI_PRESENT
    if (instance->wsi.surface_enabled)
        if (auto command = gdi_swapchain_proc(instance, name)) return command;
#endif
    if (auto command = wsi_instance_proc(instance, name))
        return command;
    if (auto command = debug_utils_instance_proc(instance, name))
        return command;
#if !defined(OSVGPU_DEBUG_REPORT_MUTED_FIXTURE)
    if (instance->debug_report_enabled) {
        PROC(vkCreateDebugReportCallbackEXT, create_debug_report_callback);
        PROC(vkDestroyDebugReportCallbackEXT, destroy_debug_report_callback);
        PROC(vkDebugReportMessageEXT, debug_report_message);
    }
#endif
    PROC(vkEnumeratePhysicalDevices, enumerate_physical_devices);
    if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
        instance->api_version >= VK_API_VERSION_1_1)
        PROC(vkEnumeratePhysicalDeviceGroups, enumerate_physical_device_groups);
    if (instance->device_group_creation_enabled)
        PROC(vkEnumeratePhysicalDeviceGroupsKHR, enumerate_physical_device_groups);
    if (instance->device_group_creation_enabled && !instance->wsi.surface_enabled) {
        PROC(vkGetDeviceGroupPeerMemoryFeaturesKHR, get_singleton_peer_memory_features);
        PROC(vkCmdSetDeviceMaskKHR, cmd_set_singleton_device_mask);
        PROC(vkCmdDispatchBaseKHR, cmd_dispatch_base);
    }
    PROC(vkGetPhysicalDeviceFeatures, get_features);
    PROC(vkGetPhysicalDeviceProperties, get_properties);
    PROC(vkGetPhysicalDeviceFormatProperties, get_format_properties);
    PROC(vkGetPhysicalDeviceImageFormatProperties, get_image_format_properties);
    PROC(vkGetPhysicalDeviceQueueFamilyProperties, get_queue_family_properties);
    PROC(vkGetPhysicalDeviceMemoryProperties, get_memory_properties);
    PROC(vkGetPhysicalDeviceSparseImageFormatProperties, get_sparse_image_format_properties);
    PROC(vkEnumerateDeviceExtensionProperties, enumerate_device_extensions);
    PROC(vkEnumerateDeviceLayerProperties, enumerate_device_layers);
    PROC(vkCreateDevice, create_device);
    PROC(vkGetDeviceProcAddr, get_device_proc_addr);
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (instance->external_memory_capabilities_enabled) {
        PROC(vkGetMemoryWin32HandleKHR, get_memory_win32);
        PROC(vkGetMemoryWin32HandlePropertiesKHR, get_memory_win32_properties);
    }
    if (instance->external_semaphore_capabilities_enabled) {
        PROC(vkImportSemaphoreWin32HandleKHR, import_semaphore_win32);
        PROC(vkGetSemaphoreWin32HandleKHR, get_semaphore_win32);
    }
#endif
#ifdef _WIN32
    if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
        instance->api_version >= VK_API_VERSION_1_1) {
        PROC(vkGetDeviceGroupPeerMemoryFeatures, get_singleton_peer_memory_features);
        PROC(vkCmdSetDeviceMask, cmd_set_singleton_device_mask);
    }
#endif
#ifdef _WIN32
    if (auto command = host_write_proc_addr(VK_NULL_HANDLE, name)) return command;
    // VK_EXT_pageable_device_local_memory depends on properties2.
    if (instance->properties2_enabled)
        if (auto command = memory_priority_proc_addr(VK_NULL_HANDLE, name)) return command;
    PROC(vkGetBufferMemoryRequirements2KHR, get_buffer_memory_requirements2<>);
    PROC(vkGetImageMemoryRequirements2KHR, get_image_memory_requirements2<>);
    PROC(vkGetImageSparseMemoryRequirements2KHR, get_image_sparse_memory_requirements2<>);
    PROC(vkGetImageSparseMemoryRequirements, get_image_sparse_memory_requirements);
    PROC(vkBindBufferMemory2KHR, bind_buffer_memory2<>);
    PROC(vkBindImageMemory2KHR, bind_image_memory2<>);
    if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
        instance->api_version >= VK_API_VERSION_1_1)
        if (auto command = core11_device_proc(name)) return command;
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    const bool push_constants = !std::strcmp(name, "vkCmdPushConstants");
    if (push_constants || !std::strcmp(name, "vkCmdBindDescriptorSets")) {
        discovery_lock_guard guard(instance->discovery_lock);
        if (discover_instance_adapters(instance) == VK_SUCCESS)
            for (uint32_t i = 0; i < instance->physical_count; ++i) {
                auto *physical = instance->physical_devices[i];
                if (physical->seen_generation == instance->adapter_generation &&
                    physical_graphics_enabled(physical, true, true, true, true))
                    return push_constants ?
                        reinterpret_cast<PFN_vkVoidFunction>(cmd_push_constants) :
                        reinterpret_cast<PFN_vkVoidFunction>(cmd_bind_descriptor_sets);
            }
    }
#endif
    if (auto command = osvgpu_draw_proc(name, true, ~0u)) {
        discovery_lock_guard guard(instance->discovery_lock);
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
        if (discover_instance_adapters(instance) == VK_SUCCESS)
            for (uint32_t i = 0; i < instance->physical_count; ++i) {
                auto *physical = instance->physical_devices[i];
                if (physical->seen_generation == instance->adapter_generation &&
                    osvgpu_draw_command_available(physical, name)) return command;
            }
#else
        (void)command;
#endif
    }
    // The dynamic state fixture resolves the same sample mask name below.
    if (auto command = restriction_instance_command(name)) {
        discovery_lock_guard guard(instance->discovery_lock);
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
        if (discover_instance_adapters(instance) == VK_SUCCESS)
            for (uint32_t i = 0; i < instance->physical_count; ++i) {
                auto *physical = instance->physical_devices[i];
                if (physical->seen_generation == instance->adapter_generation &&
                    physical_restriction_available(physical))
                    return command;
            }
#else
        (void)command;
#endif
    }
    if (auto command = introspection_instance_proc_addr(instance, name)) return command;
    if (!std::strcmp(name, "vkCmdClearDepthStencilImage")) {
        discovery_lock_guard guard(instance->discovery_lock);
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
        if (discover_instance_adapters(instance) == VK_SUCCESS)
            for (uint32_t i = 0; i < instance->physical_count; ++i) {
                auto *physical = instance->physical_devices[i];
                if (physical->seen_generation == instance->adapter_generation &&
                    physical_depth_enabled(physical))
                    return reinterpret_cast<PFN_vkVoidFunction>(cmd_clear_depth_stencil_image);
            }
#endif
        return nullptr;
    }
    const auto compute_proc = spirv_compute_proc_addr(name);
    if (auto command = spirv_graphics_proc_addr(name, true, true); command || compute_proc) {
        discovery_lock_guard guard(instance->discovery_lock);
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
        if (discover_instance_adapters(instance) == VK_SUCCESS)
            for (uint32_t i = 0; i < instance->physical_count; ++i) {
                auto *physical = instance->physical_devices[i];
                if (physical->seen_generation != instance->adapter_generation) continue;
                const auto flags = physical_shader_queue_flags(physical,
                    indexed_graphics_proc_addr(name) != nullptr, false,
                    !std::strcmp(name, "vkCmdClearAttachments"));
                if (command && (flags & VK_QUEUE_GRAPHICS_BIT)) return command;
                if (compute_proc && (flags & VK_QUEUE_COMPUTE_BIT)) return compute_proc;
            }
#endif
    }
    // After the graphics path, whose names take precedence as in
    // get_device_proc_addr.
#if !defined(OSVGPU_RECORDING_FIXTURE) && \
    (defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY))
    // VK_KHR_push_descriptor depends on properties2 on this 1.0 device.
    if (instance->properties2_enabled)
        if (auto command = push_descriptor_command(name, true)) {
            discovery_lock_guard guard(instance->discovery_lock);
            if (discover_instance_adapters(instance) == VK_SUCCESS)
                for (uint32_t i = 0; i < instance->physical_count; ++i) {
                    auto *physical = instance->physical_devices[i];
                    if (physical->seen_generation == instance->adapter_generation &&
                        physical_push_descriptor_supported(physical))
                        return command;
                }
        }
#endif
    PFN_vkVoidFunction recording = nullptr;
    if (recording_instance_proc(instance, name, &recording)) return recording;
    PROC(vkDestroyDevice, destroy_device);
    PROC(vkGetDeviceQueue, get_device_queue);
    PROC(vkCreateCommandPool, create_command_pool);
    PROC(vkDestroyCommandPool, destroy_command_pool);
    PROC(vkAllocateCommandBuffers, allocate_command_buffers);
    PROC(vkFreeCommandBuffers, free_command_buffers);
    PROC(vkResetCommandPool, reset_command_pool);
    PROC(vkTrimCommandPoolKHR, trim_command_pool_khr);
    PROC(vkResetCommandBuffer, reset_command_buffer);
    PROC(vkBeginCommandBuffer, begin_command_buffer);
    PROC(vkCmdCopyBuffer, cmd_copy_buffer);
    PROC(vkCmdCopyBufferToImage, cmd_copy_buffer_to_image);
    PROC(vkCmdCopyImageToBuffer, cmd_copy_image_to_buffer);
    PROC(vkCmdCopyImage, cmd_copy_image);
    PROC(vkCmdUpdateBuffer, cmd_update_buffer);
    PROC(vkCmdFillBuffer, cmd_fill_buffer);
    if (auto command = dynamic_state_proc(name, dynamic_state_instance_groups()))
        return command;
    if (auto command = raster_instance_proc(instance, name))
        return command;
    if (auto command = output_instance_proc(instance, name))
        return command;
    PROC(vkCmdPipelineBarrier, cmd_pipeline_barrier);
    PROC(vkCmdExecuteCommands, cmd_execute_commands);
    PROC(vkEndCommandBuffer, end_command_buffer);
    PROC(vkQueueWaitIdle, queue_wait_idle);
    PROC(vkDeviceWaitIdle, device_wait_idle);
    PROC(vkQueueSubmit, queue_submit);
    PROC(vkCreateFence, create_fence);
    PROC(vkDestroyFence, destroy_fence);
    PROC(vkGetFenceStatus, get_fence_status);
    PROC(vkResetFences, reset_fences);
    PROC(vkWaitForFences, wait_for_fences);
    PROC(vkCreateSemaphore, create_semaphore);
    PROC(vkDestroySemaphore, destroy_semaphore);
    if (instance->properties2_enabled) {
        PROC(vkGetSemaphoreCounterValueKHR, get_semaphore_counter_value);
        PROC(vkSignalSemaphoreKHR, signal_semaphore);
        PROC(vkWaitSemaphoresKHR, wait_semaphores);
    }
    PROC(vkCreateShaderModule, create_shader_module);
    PROC(vkDestroyShaderModule, destroy_shader_module);
    PROC(vkCreateSampler, create_sampler);
    PROC(vkDestroySampler, destroy_sampler);
    PROC(vkCreateBufferView, create_buffer_view);
    PROC(vkDestroyBufferView, destroy_buffer_view);
    PROC(vkCreateEvent, create_event);
    PROC(vkDestroyEvent, destroy_event);
    PROC(vkGetEventStatus, get_event_status);
    PROC(vkCreatePipelineCache, create_pipeline_cache);
    PROC(vkDestroyPipelineCache, destroy_pipeline_cache);
    PROC(vkGetPipelineCacheData, get_pipeline_cache_data);
    PROC(vkMergePipelineCaches, merge_pipeline_caches);
    PROC(vkSetEvent, set_event);
    PROC(vkResetEvent, reset_event);
    PROC(vkCreateBuffer, create_buffer);
    PROC(vkGetDescriptorSetLayoutSupportKHR, get_descriptor_set_layout_support);
    PROC(vkCreateDescriptorSetLayout, create_descriptor_set_layout);
    PROC(vkDestroyDescriptorSetLayout, destroy_descriptor_set_layout);
    PROC(vkCreatePipelineLayout, create_pipeline_layout);
    PROC(vkDestroyPipelineLayout, destroy_pipeline_layout);
    PROC(vkCreateDescriptorPool, create_descriptor_pool);
    PROC(vkDestroyDescriptorPool, destroy_descriptor_pool);
    PROC(vkResetDescriptorPool, reset_descriptor_pool);
    PROC(vkAllocateDescriptorSets, allocate_descriptor_sets);
    PROC(vkFreeDescriptorSets, free_descriptor_sets);
    PROC(vkUpdateDescriptorSets, update_descriptor_sets);
    PROC(vkCreateImage, create_image);
    PROC(vkDestroyImage, destroy_image);
    PROC(vkCreateImageView, create_image_view);
    PROC(vkDestroyImageView, destroy_image_view);
    PROC(vkGetImageMemoryRequirements, get_image_memory_requirements);
    PROC(vkBindImageMemory, bind_image_memory);
    PROC(vkGetImageSubresourceLayout, get_image_subresource_layout);
    PROC(vkDestroyBuffer, destroy_buffer);
    PROC(vkGetBufferMemoryRequirements, get_buffer_memory_requirements);
    PROC(vkAllocateMemory, allocate_memory);
    PROC(vkFreeMemory, free_memory);
    PROC(vkBindBufferMemory, bind_buffer_memory);
    PROC(vkMapMemory, map_memory);
    PROC(vkUnmapMemory, unmap_memory);
    PROC(vkFlushMappedMemoryRanges, flush_mapped_ranges);
    PROC(vkInvalidateMappedMemoryRanges, invalidate_mapped_ranges);
    if (auto command = render_object_proc_addr(name))
        return command;
    if (auto proc = osvgpu_memory_instance_proc(name)) return proc;
    if (auto command = host_object_proc_addr(VK_NULL_HANDLE, name, instance))
        return command;
    if (auto proc = osvgpu_transfer2_instance_proc(instance, name)) return proc;
    if (auto proc = calibrated_timestamps_instance_proc(instance, name)) return proc;
    if (auto proc = osvgpu_host_image_copy_instance_proc(instance, name)) return proc;
    if (auto proc = host_query_reset_instance_proc(instance, name)) return proc;
#ifndef OSVGPU_DEBUG_REPORT_MUTED_FIXTURE
    if (auto proc = debug_marker_proc(name, VK_NULL_HANDLE, instance->debug_report_enabled))
        return proc;
#endif
    if (auto proc = validation_cache_proc(name, VK_NULL_HANDLE)) return proc;
    if (auto proc = synchronization2_instance_proc(instance, name)) return proc;
#endif
#undef PROC
    return nullptr;
}
