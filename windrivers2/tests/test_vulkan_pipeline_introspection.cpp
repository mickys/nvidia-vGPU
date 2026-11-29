// SPDX-License-Identifier: MIT
// Pipeline introspection and identification:
//   VK_KHR_pipeline_executable_properties, VK_EXT_pipeline_properties,
//   VK_EXT_shader_module_identifier and VK_EXT_pipeline_creation_cache_control.
//
// Expected values for statistics and machine code do not come from the driver:
// the program loads the shader compiler DLL itself, compiles the same SPIR-V and
// compares what the driver reports with that output, byte for byte.
//
// All Vulkan calls are valid usage, except in the group "robustness", which
// exists only in the fixture and proves nothing about a command. Failures are
// injected only through VkAllocationCallbacks.
//
//   test_vulkan_pipeline_introspection.exe loader <vulkan-1.dll> [<icd.dll>]
//   test_vulkan_pipeline_introspection.exe icd <icd.dll>
//       --compiler=<osvgpu-shader-compiler.dll> [--require-graphics]
//       [--require-compute] [--require-resources] [--dump-modules=<dir>]
//     "loader" goes through a Khronos loader; with an ICD path the loader uses
//     VK_LUNARG_direct_driver_loading in exclusive mode. "icd" calls the ICD's
//     vk_icdGetInstanceProcAddr with no loader. Reads vertex.spv and
//     fragment.spv (assembled from tests/spirv/) from the current directory,
//     and compute.spv when the queue family also supports compute.
//     The compiler must export the graphics, graphics-resources and compute
//     entry points that the tested ICD calls.
//   test_vulkan_pipeline_introspection_fixture.exe fixture --compiler=<dll>
//       [--transfer-only] [--no-compute]
//     (-DOSVGPU_INTROSPECTION_FIXTURE) links the ICD with mocked WDDM
//     callbacks. The ICD loads the compiler DLL beside the program.
//
// On a device without a graphics queue family the program checks that none of
// the extensions or commands is offered, and exits 0 (3 with
// --require-graphics).
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_INTROSPECTION_FIXTURE
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include "../include/osvgpu/compiler.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static long checks;
#define CHECK(expression) do { \
    ++checks; \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)
#define OK(call) CHECK((call) == VK_SUCCESS)

#ifdef OSVGPU_INTROSPECTION_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);

namespace fixture {
static bool graphics = true, compute = true, raster_output = false;
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
static D3DKMT_HANDLE next_allocation = 100;
static SRWLOCK allocation_lock = SRWLOCK_INIT;
static long allocations_created, allocations_destroyed;

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{
    const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 11;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    *info = {};
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
    if (graphics) {
        info->features |= OSVGPU_UMD_FEATURE_SPIRV_SUBMIT |
            OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
        // The extended profile adds dynamic viewport and scissor; the others
        // add pipeline layouts with uniform buffers and push constants.
        info->reserved = OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
            OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
            OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
            OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM |
            OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT;
        if (raster_output)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE |
                OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_BIAS;
        if (compute) info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{
    args->hDevice = 22;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 33;
    args->pCommandBuffer = command_buffer;
    args->CommandBufferSize = sizeof(command_buffer);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    AcquireSRWLockExclusive(&allocation_lock);
    args->pAllocationInfo[0].hAllocation = next_allocation++;
    ++allocations_created;
    ReleaseSRWLockExclusive(&allocation_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *)
{
    AcquireSRWLockExclusive(&allocation_lock);
    ++allocations_destroyed;
    ReleaseSRWLockExclusive(&allocation_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }
static bool adapter_at(void *, uint32_t index, LUID *out, bool *candidate, bool *)
{
    if (index) return false;
    *out = luid;
    *candidate = true;
    return true;
}
static NTSTATUS probe(void *, LUID) { return STATUS_SUCCESS; }
} // namespace fixture

extern const osvgpu_wddm_calls fixture_wddm_calls{fixture::open_adapter,
    fixture::query_adapter, fixture::create_device, fixture::create_context,
    fixture::create_allocation, fixture::destroy_allocation, fixture::destroy_context,
    fixture::destroy_device, fixture::close_adapter, nullptr, nullptr, nullptr, nullptr};
bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == fixture::luid.LowPart &&
        candidate.HighPart == fixture::luid.HighPart;
}
bool fixture_wddm_pin_module() { return true; }
#endif

// Counts live application allocations and can fail the Nth one from now.
struct Tracker {
    long live = 0, total = 0, failed = 0, fail_after = -1;
    VkAllocationCallbacks callbacks{};
    static void *VKAPI_CALL allocate(void *context, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *tracker = static_cast<Tracker *>(context);
        if (tracker->fail_after == 0) { ++tracker->failed; return nullptr; }
        if (tracker->fail_after > 0) --tracker->fail_after;
        void *memory = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
        if (memory) { ++tracker->live; ++tracker->total; }
        return memory;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t, VkSystemAllocationScope)
    {
        return nullptr;
    }
    static void VKAPI_CALL release(void *context, void *memory)
    {
        if (!memory) return;
        --static_cast<Tracker *>(context)->live;
        _aligned_free(memory);
    }
    Tracker()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
};

static const char *const extension_names[4] = {
    VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME,
    VK_EXT_PIPELINE_PROPERTIES_EXTENSION_NAME,
    VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME,
    VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME};
static const uint32_t extension_versions[4] = {
    VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_SPEC_VERSION,
    VK_EXT_PIPELINE_PROPERTIES_SPEC_VERSION,
    VK_EXT_SHADER_MODULE_IDENTIFIER_SPEC_VERSION,
    VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_SPEC_VERSION};
enum { EXECUTABLES = 1, PROPERTIES = 2, IDENTIFIERS = 4, CACHE_CONTROL = 8, ALL = 15 };
struct CommandName { const char *name; int extension; };
static const CommandName command_names[6] = {
    {"vkGetPipelineExecutablePropertiesKHR", EXECUTABLES},
    {"vkGetPipelineExecutableStatisticsKHR", EXECUTABLES},
    {"vkGetPipelineExecutableInternalRepresentationsKHR", EXECUTABLES},
    {"vkGetPipelinePropertiesEXT", PROPERTIES},
    {"vkGetShaderModuleIdentifierEXT", IDENTIFIERS},
    {"vkGetShaderModuleCreateInfoIdentifierEXT", IDENTIFIERS}};

static PFN_vkGetInstanceProcAddr gipa;
static bool direct_icd_path;
static VkDirectDriverLoadingListLUNARG *driver_list;

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures2KHR) \
    X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceProperties2KHR) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DECLARE(name) static PFN_##name name;
INSTANCE_FUNCTIONS(DECLARE)
#undef DECLARE

struct Instance { VkInstance handle; VkPhysicalDevice physical; };
static Instance instance;
static uint32_t family;
static bool graphics_family, compute_family;
// The graphics profile with uniform buffers and push constants.
static bool resource_layouts;

static Instance create_instance()
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(create);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    std::vector<const char *> enabled{VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    if (driver_list) {
        enabled.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        info.pNext = driver_list;
    }
    info.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    info.ppEnabledExtensionNames = enabled.data();
    Instance out{};
    OK(create(&info, nullptr, &out.handle));
#define LOAD(name) name = reinterpret_cast<PFN_##name>(gipa(out.handle, #name)); CHECK(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    // Before the first enumeration.
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe};
    osvgpu_vulkan_set_discovery_backend(out.handle, &backend);
#endif
    uint32_t count = 1;
    const VkResult result = vkEnumeratePhysicalDevices(out.handle, &count, &out.physical);
    CHECK((result == VK_SUCCESS || result == VK_INCOMPLETE) && count == 1);
    return out;
}

#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreatePipelineCache) X(vkDestroyPipelineCache) X(vkGetPipelineCacheData) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline)
#define EXTENSION_FUNCTIONS(X) \
    X(vkGetPipelineExecutablePropertiesKHR) X(vkGetPipelineExecutableStatisticsKHR) \
    X(vkGetPipelineExecutableInternalRepresentationsKHR) X(vkGetPipelinePropertiesEXT) \
    X(vkGetShaderModuleIdentifierEXT) X(vkGetShaderModuleCreateInfoIdentifierEXT)

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
#define MEMBER(name) PFN_##name name = nullptr;
    DEVICE_FUNCTIONS(MEMBER)
    EXTENSION_FUNCTIONS(MEMBER)
#undef MEMBER
    PFN_vkCreateComputePipelines vkCreateComputePipelines = nullptr; // compute only
};

struct FeatureChain {
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executables{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    VkPhysicalDevicePipelinePropertiesFeaturesEXT properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_PROPERTIES_FEATURES_EXT};
    VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT identifiers{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT};
    VkPhysicalDevicePipelineCreationCacheControlFeatures cache_control{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES};
    // Links the structures selected by `mask` in front of `tail`.
    void *link(int mask, void *tail)
    {
        if (mask & CACHE_CONTROL) { cache_control.pNext = tail; tail = &cache_control; }
        if (mask & IDENTIFIERS) { identifiers.pNext = tail; tail = &identifiers; }
        if (mask & PROPERTIES) { properties.pNext = tail; tail = &properties; }
        if (mask & EXECUTABLES) { executables.pNext = tail; tail = &executables; }
        return tail;
    }
};

// Extensions in `extensions`, their features set to `features`.
static VkResult try_create_device(int extensions, int features, bool use_features2,
    VkDevice *out, bool color_write = false, bool raster = false,
    const char *extra = nullptr)
{
    static const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    std::vector<const char *> names;
    for (int i = 0; i < 4; ++i)
        if (extensions & (1 << i)) names.push_back(extension_names[i]);
    if (extra) names.push_back(extra);
    VkPhysicalDeviceColorWriteEnableFeaturesEXT color_write_feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT};
    if (color_write) {
        names.push_back(VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME);
        color_write_feature.colorWriteEnable = VK_TRUE;
    }
    FeatureChain chain;
    chain.executables.pipelineExecutableInfo = (features & EXECUTABLES) != 0;
    chain.properties.pipelinePropertiesIdentifier = (features & PROPERTIES) != 0;
    chain.identifiers.shaderModuleIdentifier = (features & IDENTIFIERS) != 0;
    chain.cache_control.pipelineCreationCacheControl = (features & CACHE_CONTROL) != 0;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    // A feature structure may be chained only with its extension enabled.
    void *head = chain.link(extensions, color_write ? &color_write_feature : nullptr);
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT raster_feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT output_feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    if (raster) {
        names.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
        output_feature.extendedDynamicState2 = VK_TRUE;
        output_feature.pNext = head;
        head = &output_feature;
        names.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
        raster_feature.extendedDynamicState = VK_TRUE;
        raster_feature.pNext = head;
        head = &raster_feature;
    }
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    if (use_features2) {
        features2.pNext = head;
        head = &features2;
    }
    info.pNext = head;
    return vkCreateDevice(instance.physical, &info, nullptr, out);
}

static Device load_device(VkDevice handle, int extensions)
{
    Device out;
    out.handle = handle;
#define LOAD(name) \
    out.name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(handle, #name)); \
    CHECK(out.name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    if (compute_family) {
        out.vkCreateComputePipelines = reinterpret_cast<PFN_vkCreateComputePipelines>(
            vkGetDeviceProcAddr(handle, "vkCreateComputePipelines"));
        CHECK(out.vkCreateComputePipelines);
    }
    int index = 0;
#define LOAD(function) \
    out.function = reinterpret_cast<PFN_##function>(vkGetDeviceProcAddr(handle, #function)); \
    CHECK(!std::strcmp(command_names[index].name, #function)); \
    CHECK((out.function != nullptr) == ((extensions & command_names[index].extension) != 0)); \
    ++index;
    EXTENSION_FUNCTIONS(LOAD)
#undef LOAD
    return out;
}

static Device make_device(int extensions, int features, bool use_features2 = true)
{
    VkDevice handle = VK_NULL_HANDLE;
    OK(try_create_device(extensions, features, use_features2, &handle));
    return load_device(handle, extensions);
}

// ---------------------------------------------------------------------------
// Shaders, and the compiler as the independent source of expected values.

typedef std::vector<uint32_t> Words;
typedef std::vector<unsigned char> Bytes;
static Words vertex_words, fragment_words, fragment_quarter_words, compute_words;

static Words read_words(const char *path)
{
    FILE *file = std::fopen(path, "rb");
    CHECK(file);
    Words words(4096);
    const size_t bytes = std::fread(words.data(), 1, words.size() * 4, file);
    CHECK(bytes && !(bytes % 4) && std::feof(file) && !std::ferror(file));
    std::fclose(file);
    words.resize(bytes / 4);
    return words;
}

// The one OpConstant 0.5 of the fragment shader becomes 0.25.
static Words quarter_scale(Words words)
{
    unsigned changed = 0;
    for (size_t at = 5; at < words.size();) {
        const uint32_t count = words[at] >> 16, opcode = words[at] & 0xffff;
        CHECK(count && at + count <= words.size());
        if (opcode == 43 /* OpConstant */ && count == 4 && words[at + 3] == 0x3f000000u) {
            words[at + 3] = 0x3e800000u;
            ++changed;
        }
        at += count;
    }
    CHECK(changed == 1);
    return words;
}

// Where the instruction with `opcode` starts: the first one, or the last.
static size_t instruction_at(const Words &words, uint32_t opcode, bool last)
{
    size_t found = 0;
    for (size_t at = 5; at < words.size();) {
        const uint32_t count = words[at] >> 16;
        CHECK(count && at + count <= words.size());
        if ((words[at] & 0xffff) == opcode) {
            found = at;
            if (!last) break;
        }
        at += count;
    }
    CHECK(found);
    return found;
}

static Words with_nop(Words words, size_t at)
{
    words.insert(words.begin() + static_cast<std::ptrdiff_t>(at), 0x00010000u); // OpNop
    return words;
}

static const char *dump_directory;

static void dump_module(const char *name, int index, const Words &words)
{
    if (!dump_directory) return;
    char path[MAX_PATH];
    std::snprintf(path, sizeof(path), "%s\\%s-%d.spv", dump_directory, name, index);
    FILE *file = std::fopen(path, "wb");
    CHECK(file);
    CHECK(std::fwrite(words.data(), 4, words.size(), file) == words.size());
    CHECK(!std::fclose(file));
}

// Variants of the fragment module, every one valid SPIR-V (--dump-modules
// writes them for spirv-val), each different from the original and from the
// others. Several differ from each other only far into the function body.
static std::vector<Words> fragment_module_variants()
{
    std::vector<Words> out;
    Words words = fragment_words;
    words[2] += 1; // the generator's magic number
    out.push_back(words);
    words = fragment_words;
    words[3] += 1; // the ID bound
    out.push_back(words);
    // Each scalar constant, by one bit.
    for (size_t at = 5; at < fragment_words.size();) {
        const uint32_t count = fragment_words[at] >> 16;
        if ((fragment_words[at] & 0xffff) == 43 /* OpConstant */ && count == 4) {
            words = fragment_words;
            words[at + 3] ^= 1;
            out.push_back(words);
        }
        at += count;
    }
    // The operands of the commutative multiplication, exchanged.
    const size_t multiply = instruction_at(fragment_words, 133 /* OpFMul */, true);
    words = fragment_words;
    std::swap(words[multiply + 3], words[multiply + 4]);
    CHECK(words != fragment_words);
    out.push_back(words);
    // Two modules of equal size: a no-operation early or late in the body.
    const size_t first = instruction_at(fragment_words, 248 /* OpLabel */, false) + 2;
    const size_t last = instruction_at(fragment_words, 253 /* OpReturn */, true);
    CHECK(first < last);
    out.push_back(with_nop(fragment_words, first));
    out.push_back(with_nop(fragment_words, last));
    CHECK(out.size() >= 7 && out[out.size() - 1] != out[out.size() - 2] &&
        out[out.size() - 1].size() == out[out.size() - 2].size());
    return out;
}

struct Variant {
    const char *label, *vertex_entry;
    bool quarter;
    float viewport_width;
    bool dynamic; // viewport and scissor
};
static const Variant variant_a{"A", "copyPosition", false, 24, false};
static const Variant variant_b{"B", "offsetPosition", false, 24, false}; // other vertex entry
static const Variant variant_c{"C", "copyPosition", true, 24, false};    // other fragment code
static const Variant variant_d{"D", "copyPosition", false, 16, false};   // other viewport
static const Variant variant_e{"E", "copyPosition", false, 24, true};    // dynamic viewport

struct Expected {
    uint32_t gprs, local_bytes;
    Bytes code;
};
static HMODULE compiler;

static void compile_expected(const Variant &variant, Expected (&out)[2])
{
    using compile_fn = int (*)(const osvgpu_spirv_request *, const osvgpu_spirv_request *,
        osvgpu_spirv_graphics *, char *, uint32_t);
    const auto compile_address = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_graphics");
    const auto free_address = GetProcAddress(compiler, "osvgpu_compiler_free");
    compile_fn compile;
    osvgpu_compiler_free_fn release;
    std::memcpy(&compile, &compile_address, sizeof(compile));
    std::memcpy(&release, &free_address, sizeof(release));
    CHECK(compile && release);
    const Words &fragment = variant.quarter ? fragment_quarter_words : fragment_words;
    const osvgpu_spirv_request vertex_request{sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
        OSVGPU_SPIRV_VERTEX, 89, static_cast<uint32_t>(vertex_words.size()),
        static_cast<uint32_t>(std::strlen(variant.vertex_entry)), vertex_words.data(),
        variant.vertex_entry};
    const osvgpu_spirv_request fragment_request{sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
        OSVGPU_SPIRV_FRAGMENT, 89, static_cast<uint32_t>(fragment.size()), 5, fragment.data(),
        "shade"};
    osvgpu_spirv_graphics pair{};
    pair.vertex.size = pair.fragment.size = sizeof(pair.vertex);
    pair.vertex.abi = pair.fragment.abi = OSVGPU_COMPILER_ABI;
    char error[256]{};
    CHECK(!compile(&vertex_request, &fragment_request, &pair, error, sizeof(error)));
    osvgpu_compiled_program *programs[2] = {&pair.vertex, &pair.fragment};
    for (int i = 0; i < 2; ++i) {
        CHECK(programs[i]->code && programs[i]->code_bytes >= 16 && programs[i]->gprs);
        const auto *code = static_cast<const unsigned char *>(programs[i]->code);
        out[i] = {programs[i]->gprs, programs[i]->local_bytes,
            Bytes(code, code + programs[i]->code_bytes)};
        release(programs[i]);
    }
}

static VkShaderModuleCreateInfo module_info(const Words &words)
{
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * 4;
    info.pCode = words.data();
    return info;
}

struct Objects {
    Device d;
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE,
        fragment_quarter = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

static Objects make_objects(const Device &d)
{
    Objects o;
    o.d = d;
    const Words *sources[3] = {&vertex_words, &fragment_words, &fragment_quarter_words};
    VkShaderModule *modules[3] = {&o.vertex, &o.fragment, &o.fragment_quarter};
    for (int i = 0; i < 3; ++i) {
        const VkShaderModuleCreateInfo info = module_info(*sources[i]);
        OK(d.vkCreateShaderModule(d.handle, &info, nullptr, modules[i]));
    }
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    OK(d.vkCreatePipelineLayout(d.handle, &layout, nullptr, &o.layout));
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    OK(d.vkCreateRenderPass(d.handle, &pass, nullptr, &o.pass));
    return o;
}

static void destroy_objects(Objects &o)
{
    o.d.vkDestroyPipelineLayout(o.d.handle, o.layout, nullptr);
    o.d.vkDestroyRenderPass(o.d.handle, o.pass, nullptr);
    o.d.vkDestroyShaderModule(o.d.handle, o.vertex, nullptr);
    o.d.vkDestroyShaderModule(o.d.handle, o.fragment, nullptr);
    o.d.vkDestroyShaderModule(o.d.handle, o.fragment_quarter, nullptr);
}

// Everything a VkGraphicsPipelineCreateInfo points to, for one variant.
struct PipelineDescription {
    VkPipelineShaderStageCreateInfo stages[2]{};
    VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkViewport view{2, 3, 24, 16, 0, 1};
    VkRect2D scissor{{3, 4}, {22, 14}};
    VkPipelineViewportStateCreateInfo viewport{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rasterization{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend_attachment{};
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dynamic_states[2]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};

    PipelineDescription() = default;
    PipelineDescription(const PipelineDescription &) = delete;

    void fill(const Objects &o, const Variant &variant, VkPipelineCreateFlags flags)
    {
        for (auto &stage : stages)
            stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = o.vertex;
        stages[0].pName = variant.vertex_entry;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = variant.quarter ? o.fragment_quarter : o.fragment;
        stages[1].pName = "shade";
        input.vertexBindingDescriptionCount = 1;
        input.pVertexBindingDescriptions = &binding;
        input.vertexAttributeDescriptionCount = 1;
        input.pVertexAttributeDescriptions = &attribute;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        view.width = variant.viewport_width;
        viewport.viewportCount = 1;
        viewport.pViewports = &view;
        viewport.scissorCount = 1;
        viewport.pScissors = &scissor;
        rasterization.lineWidth = 1.0f;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        blend_attachment.colorWriteMask = 15;
        blend.attachmentCount = 1;
        blend.pAttachments = &blend_attachment;
        info.flags = flags;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &input;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &rasterization;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blend;
        if (variant.dynamic) {
            viewport.pViewports = nullptr;
            viewport.pScissors = nullptr;
            dynamic.dynamicStateCount = 2;
            dynamic.pDynamicStates = dynamic_states;
        }
        info.pDynamicState = variant.dynamic ? &dynamic : nullptr;
        info.layout = o.layout;
        info.renderPass = o.pass;
        info.basePipelineIndex = -1;
    }
};

static VkPipeline make_pipeline(const Objects &o, const Variant &variant,
    VkPipelineCreateFlags flags = 0, VkPipelineCache cache = VK_NULL_HANDLE,
    const VkAllocationCallbacks *allocator = nullptr)
{
    PipelineDescription description;
    description.fill(o, variant, flags);
    VkPipeline pipeline = VK_NULL_HANDLE;
    OK(o.d.vkCreateGraphicsPipelines(o.d.handle, cache, 1, &description.info, allocator,
        &pipeline));
    CHECK(pipeline);
    return pipeline;
}

static std::string hex(const uint8_t *bytes, size_t count)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < count; ++i) {
        out += digits[bytes[i] >> 4];
        out += digits[bytes[i] & 15];
    }
    return out;
}

static bool terminated_text(const char *text, size_t size)
{
    return text[0] && std::memchr(text, 0, size);
}

// ---------------------------------------------------------------------------
static void test_without_dependency();

static void test_discovery()
{
    test_without_dependency();
    uint32_t total = 0;
    OK(vkEnumerateDeviceExtensionProperties(instance.physical, nullptr, &total, nullptr));
    std::vector<VkExtensionProperties> list(total + 2);
    uint32_t count = total + 2;
    OK(vkEnumerateDeviceExtensionProperties(instance.physical, nullptr, &count, list.data()));
    CHECK(count == total);
    for (int i = 0; i < 4; ++i) {
        int found = 0;
        for (uint32_t j = 0; j < count; ++j)
            if (!std::strcmp(list[j].extensionName, extension_names[i])) {
                ++found;
                CHECK(list[j].specVersion == extension_versions[i]);
            }
        CHECK(found == (graphics_family ? 1 : 0));
    }
    // Every shorter capacity: VK_INCOMPLETE, exactly that many, same order.
    for (uint32_t capacity = 0; capacity < total; ++capacity) {
        std::vector<VkExtensionProperties> part(total + 1);
        std::memset(part.data(), 0x5a, part.size() * sizeof(part[0]));
        uint32_t written = capacity;
        CHECK(vkEnumerateDeviceExtensionProperties(instance.physical, nullptr, &written,
            part.data()) == VK_INCOMPLETE);
        CHECK(written == capacity);
        for (uint32_t i = 0; i < capacity; ++i)
            CHECK(!std::strcmp(part[i].extensionName, list[i].extensionName));
        CHECK(static_cast<unsigned char>(part[capacity].extensionName[0]) == 0x5a);
    }
    FeatureChain chain;
    // Poison: the driver must write every queried member.
    chain.executables.pipelineExecutableInfo = 0xabab;
    chain.properties.pipelinePropertiesIdentifier = 0xabab;
    chain.identifiers.shaderModuleIdentifier = 0xabab;
    chain.cache_control.pipelineCreationCacheControl = 0xabab;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = chain.link(ALL, nullptr);
    vkGetPhysicalDeviceFeatures2KHR(instance.physical, &features);
    const VkBool32 expected = graphics_family ? VK_TRUE : VK_FALSE;
    CHECK(chain.executables.pipelineExecutableInfo == expected);
    CHECK(chain.properties.pipelinePropertiesIdentifier == expected);
    CHECK(chain.identifiers.shaderModuleIdentifier == expected);
    CHECK(chain.cache_control.pipelineCreationCacheControl == expected);
    std::printf("extensions listed: %s; features: %u\n", graphics_family ? "4 of 4" : "0 of 4",
        expected);
    if (!graphics_family) return;
    VkPhysicalDeviceShaderModuleIdentifierPropertiesEXT identifier{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_PROPERTIES_EXT};
    std::memset(identifier.shaderModuleIdentifierAlgorithmUUID, 0, VK_UUID_SIZE);
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &identifier;
    vkGetPhysicalDeviceProperties2KHR(instance.physical, &properties);
    const uint8_t zero[VK_UUID_SIZE]{};
    CHECK(std::memcmp(identifier.shaderModuleIdentifierAlgorithmUUID, zero, VK_UUID_SIZE));
    CHECK(identifier.pNext == nullptr);
    std::printf("shaderModuleIdentifierAlgorithmUUID %s\n",
        hex(identifier.shaderModuleIdentifierAlgorithmUUID, VK_UUID_SIZE).c_str());
}

// The four extensions depend on VK_KHR_get_physical_device_properties2. On an
// instance that did not enable it they are unsupported: not listed, and their
// commands do not resolve.
static void test_without_dependency()
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(create);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    const char *direct = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
    if (driver_list) {
        info.pNext = driver_list;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &direct;
    }
    VkInstance plain = VK_NULL_HANDLE;
    OK(create(&info, nullptr, &plain));
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe};
    osvgpu_vulkan_set_discovery_backend(plain, &backend);
#endif
#define PLAIN(name) const auto name##_plain = reinterpret_cast<PFN_##name>(gipa(plain, #name)); \
    CHECK(name##_plain);
    PLAIN(vkDestroyInstance) PLAIN(vkEnumeratePhysicalDevices)
    PLAIN(vkEnumerateDeviceExtensionProperties)
#undef PLAIN
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    const VkResult result = vkEnumeratePhysicalDevices_plain(plain, &count, &physical);
    CHECK((result == VK_SUCCESS || result == VK_INCOMPLETE) && count == 1);
    uint32_t total = 0;
    OK(vkEnumerateDeviceExtensionProperties_plain(physical, nullptr, &total, nullptr));
    std::vector<VkExtensionProperties> list(total + 8);
    uint32_t written = total + 8;
    OK(vkEnumerateDeviceExtensionProperties_plain(physical, nullptr, &written, list.data()));
    CHECK(written == total);
    for (uint32_t i = 0; i < written; ++i)
        for (const char *name : extension_names) CHECK(std::strcmp(list[i].extensionName, name));
    // On the ICD's own entry points nothing else can answer for the names.
    if (direct_icd_path)
        for (const auto &command : command_names) CHECK(!gipa(plain, command.name));
    std::printf("without the instance dependency: %u device extensions, none of the 4\n",
        total);
    vkDestroyInstance_plain(plain, nullptr);
}

// A device without any of the extensions resolves none of the six names. Each
// extension (with its dependency) resolves exactly its own commands.
static void test_dispatch()
{
    const int sets[] = {0, EXECUTABLES, PROPERTIES, CACHE_CONTROL, IDENTIFIERS | CACHE_CONTROL, ALL};
    for (int set : sets) {
        for (int use_features2 = 0; use_features2 < 2; ++use_features2) {
            Device d = make_device(set, set, use_features2 != 0); // checks all six names
            d.vkDestroyDevice(d.handle, nullptr);
        }
        // Enabled extension with its feature left off is also legal.
        Device d = make_device(set, 0);
        d.vkDestroyDevice(d.handle, nullptr);
    }
    // vkGetInstanceProcAddr resolves device commands of a supported extension.
    for (const auto &command : command_names)
        CHECK(gipa(instance.handle, command.name));
}

static void test_transfer_only()
{
    for (int i = 0; i < 4; ++i) {
        // VK_EXT_shader_module_identifier depends on cache control.
        const int set = (1 << i) | ((1 << i) == IDENTIFIERS ? CACHE_CONTROL : 0);
        VkDevice handle = VK_NULL_HANDLE;
        CHECK(try_create_device(set, 0, false, &handle) == VK_ERROR_EXTENSION_NOT_PRESENT);
        CHECK(!handle);
    }
    VkDevice handle = VK_NULL_HANDLE;
    OK(try_create_device(0, 0, false, &handle)); // control: the same request without them
    for (const auto &command : command_names) {
        CHECK(!vkGetDeviceProcAddr(handle, command.name));
        if (direct_icd_path) CHECK(!gipa(instance.handle, command.name));
    }
    CHECK(vkGetDeviceProcAddr(handle, "vkCreateShaderModule"));
    if (direct_icd_path) CHECK(gipa(instance.handle, "vkCreateShaderModule"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
        vkGetDeviceProcAddr(handle, "vkDestroyDevice"));
    destroy(handle, nullptr);
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    // Feature structures from extensions the device does not offer are skipped.
    static const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR unavailable{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR,
        nullptr, VK_TRUE};
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.pNext = &unavailable;
    OK(vkCreateDevice(instance.physical, &info, nullptr, &handle));
    destroy(handle, nullptr);
#endif
}

struct Identifier {
    uint32_t size;
    uint8_t bytes[VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT];
    bool operator==(const Identifier &other) const
    {
        return size == other.size && !std::memcmp(bytes, other.bytes, size);
    }
    bool operator!=(const Identifier &other) const { return !(*this == other); }
};

static Identifier take(const VkShaderModuleIdentifierEXT &raw)
{
    CHECK(raw.sType == VK_STRUCTURE_TYPE_SHADER_MODULE_IDENTIFIER_EXT);
    CHECK(raw.identifierSize && raw.identifierSize <= VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT);
    Identifier out{raw.identifierSize, {}};
    std::memcpy(out.bytes, raw.identifier, raw.identifierSize);
    return out;
}

static Identifier identifier_of_module(const Device &d, VkShaderModule module)
{
    VkShaderModuleIdentifierEXT raw{VK_STRUCTURE_TYPE_SHADER_MODULE_IDENTIFIER_EXT};
    std::memset(raw.identifier, 0x5a, sizeof(raw.identifier));
    raw.identifierSize = 0xabab;
    d.vkGetShaderModuleIdentifierEXT(d.handle, module, &raw);
    CHECK(raw.pNext == nullptr);
    return take(raw);
}

static Identifier identifier_of_info(const Device &d, const Words &words)
{
    // A private copy at another address: only the contents may matter.
    const Words copy = words;
    const VkShaderModuleCreateInfo info = module_info(copy);
    VkShaderModuleIdentifierEXT raw{VK_STRUCTURE_TYPE_SHADER_MODULE_IDENTIFIER_EXT};
    std::memset(raw.identifier, 0xa5, sizeof(raw.identifier));
    raw.identifierSize = 0xabab;
    d.vkGetShaderModuleCreateInfoIdentifierEXT(d.handle, &info, &raw);
    return take(raw);
}

static void test_module_identifiers()
{
    Device d = make_device(ALL, ALL);
    // Before any module exists.
    const Identifier early = identifier_of_info(d, vertex_words);
    Objects o = make_objects(d);
    const Words *sources[3] = {&vertex_words, &fragment_words, &fragment_quarter_words};
    const VkShaderModule modules[3] = {o.vertex, o.fragment, o.fragment_quarter};
    Identifier ids[3];
    for (int i = 0; i < 3; ++i) {
        ids[i] = identifier_of_module(d, modules[i]);
        CHECK(identifier_of_info(d, *sources[i]) == ids[i]);
        CHECK(identifier_of_module(d, modules[i]) == ids[i]);
        std::printf("module %d identifier size %u: %s\n", i, ids[i].size,
            hex(ids[i].bytes, ids[i].size).c_str());
    }
    CHECK(early == ids[0]);
    CHECK(ids[0] != ids[1]);
    CHECK(ids[0] != ids[2]);
    CHECK(ids[1] != ids[2]); // the two differ in a single word
    // Small valid changes of the code, up to its last instructions.
    {
        const std::vector<Words> variants = fragment_module_variants();
        std::vector<Identifier> seen{ids[1]};
        for (size_t i = 0; i < variants.size(); ++i) {
            dump_module("fragment-variant", static_cast<int>(i), variants[i]);
            const Identifier id = identifier_of_info(d, variants[i]);
            for (const Identifier &other : seen) CHECK(id != other);
            seen.push_back(id);
        }
        std::printf("valid module variants told apart: %u\n",
            static_cast<unsigned>(variants.size()));
    }
    // A second module object from the same code, and another device.
    const VkShaderModuleCreateInfo again = module_info(vertex_words);
    VkShaderModule second = VK_NULL_HANDLE;
    OK(d.vkCreateShaderModule(d.handle, &again, nullptr, &second));
    CHECK(identifier_of_module(d, second) == ids[0]);
    d.vkDestroyShaderModule(d.handle, second, nullptr);
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
    Device other = make_device(IDENTIFIERS | CACHE_CONTROL, IDENTIFIERS | CACHE_CONTROL);
    CHECK(identifier_of_info(other, vertex_words) == ids[0]);
    CHECK(identifier_of_info(other, fragment_words) == ids[1]);
    other.vkDestroyDevice(other.handle, nullptr);
}

static VkPipeline poisoned()
{
    return reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x5a5a5a58));
}

static void test_cache_control()
{
    Device d = make_device(ALL, ALL);
    Objects o = make_objects(d);
    const auto create = [&](uint32_t count, const VkGraphicsPipelineCreateInfo *infos,
        const VkAllocationCallbacks *allocator, VkPipeline *out) {
        for (uint32_t i = 0; i < count; ++i) out[i] = poisoned();
        return d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, count, infos, allocator, out);
    };
    const auto destroy_all = [&](VkPipeline *pipelines, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) d.vkDestroyPipeline(d.handle, pipelines[i], nullptr);
    };
    const VkPipelineCreateFlags fail = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    const VkPipelineCreateFlags early = VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;

    // This driver has no compiled pipeline to reuse here, so forbidding the
    // compile must give VK_PIPELINE_COMPILE_REQUIRED without any work.
    {
        PipelineDescription description;
        description.fill(o, variant_a, fail);
        Tracker tracker;
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        const long before = fixture::allocations_created;
#endif
        VkPipeline out = VK_NULL_HANDLE;
        CHECK(create(1, &description.info, &tracker.callbacks, &out) ==
            VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(out == VK_NULL_HANDLE);
        CHECK(tracker.total == 0);
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        CHECK(fixture::allocations_created == before);
#endif
        // Control: the same description without the flag is created.
        description.info.flags = 0;
        OK(create(1, &description.info, nullptr, &out));
        CHECK(out && out != poisoned());
        d.vkDestroyPipeline(d.handle, out, nullptr);
    }
    // A stage given only by its module identifier requires that flag, and the
    // driver cannot compile from an identifier.
    {
        PipelineDescription description;
        description.fill(o, variant_a, fail);
        const Identifier ids[2] = {identifier_of_module(d, o.vertex),
            identifier_of_module(d, o.fragment)};
        VkPipelineShaderStageModuleIdentifierCreateInfoEXT stage_ids[2]{};
        for (int i = 0; i < 2; ++i) {
            stage_ids[i] = {
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT};
            stage_ids[i].identifierSize = ids[i].size;
            stage_ids[i].pIdentifier = ids[i].bytes;
            description.stages[i].module = VK_NULL_HANDLE;
            description.stages[i].pNext = &stage_ids[i];
        }
        VkPipeline out = VK_NULL_HANDLE;
        CHECK(create(1, &description.info, nullptr, &out) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(out == VK_NULL_HANDLE);
        // Legal chain: with identifierSize 0 the structure is ignored and the
        // module is used.
        description.fill(o, variant_a, 0);
        for (int i = 0; i < 2; ++i) {
            stage_ids[i].identifierSize = 0;
            stage_ids[i].pIdentifier = nullptr;
            description.stages[i].pNext = &stage_ids[i];
        }
        OK(create(1, &description.info, nullptr, &out));
        CHECK(out && out != poisoned());
        d.vkDestroyPipeline(d.handle, out, nullptr);
    }
    // Batches.
    {
        PipelineDescription first, second, third;
        first.fill(o, variant_a, 0);
        second.fill(o, variant_b, fail);
        third.fill(o, variant_c, 0);
        VkGraphicsPipelineCreateInfo infos[3] = {first.info, second.info, third.info};
        VkPipeline out[3];
        CHECK(create(3, infos, nullptr, out) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(out[0] && out[0] != poisoned() && !out[1] && out[2] && out[2] != poisoned());
        destroy_all(out, 3);
        infos[1].flags = fail | early;
        CHECK(create(3, infos, nullptr, out) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(out[0] && out[0] != poisoned() && !out[1] && !out[2]);
        destroy_all(out, 3);
        // EARLY_RETURN on an entry that succeeds changes nothing.
        infos[0].flags = early;
        infos[1].flags = 0;
        OK(create(3, infos, nullptr, out));
        CHECK(out[0] && out[1] && out[2]);
        destroy_all(out, 3);
        // An early return after a real failure: the first allocation of the
        // first pipeline fails.
        Tracker tracker;
        tracker.fail_after = 0;
        infos[0].flags = early;
        CHECK(create(3, infos, &tracker.callbacks, out) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(tracker.failed == 1 && !out[0] && !out[1] && !out[2]);
        CHECK(tracker.total == 0 && tracker.live == 0);
        // Without the flag the same failure leaves the later entries alone.
        tracker.fail_after = 0;
        tracker.failed = 0;
        infos[0].flags = 0; // the others already have none
        // Only the first allocation fails.
        struct Once {
            static void *VKAPI_CALL allocate(void *context, size_t size, size_t alignment,
                VkSystemAllocationScope scope)
            {
                auto *tracker = static_cast<Tracker *>(context);
                void *memory = Tracker::allocate(context, size, alignment, scope);
                if (!memory) tracker->fail_after = -1;
                return memory;
            }
        };
        VkAllocationCallbacks once = tracker.callbacks;
        once.pfnAllocation = Once::allocate;
        CHECK(create(3, infos, &once, out) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(!out[0] && out[1] && out[2]);
        for (auto pipeline : out) d.vkDestroyPipeline(d.handle, pipeline, &once);
        CHECK(tracker.live == 0);
    }
    // VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT.
    {
        VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        info.flags = VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT;
        VkPipelineCache cache = VK_NULL_HANDLE;
        OK(d.vkCreatePipelineCache(d.handle, &info, nullptr, &cache));
        CHECK(cache);
        VkPipeline pipeline = make_pipeline(o, variant_a, 0, cache);
        size_t size = 0;
        OK(d.vkGetPipelineCacheData(d.handle, cache, &size, nullptr));
        CHECK(size >= sizeof(VkPipelineCacheHeaderVersionOne));
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        d.vkDestroyPipelineCache(d.handle, cache, nullptr);
    }
    // The core 1.0 creation flags are accepted. ALLOW_DERIVATIVES and
    // DERIVATIVE are used as the specification requires.
    {
        PipelineDescription base, derived;
        base.fill(o, variant_a, VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT |
            VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT);
        derived.fill(o, variant_c, VK_PIPELINE_CREATE_DERIVATIVE_BIT);
        derived.info.basePipelineIndex = 0;
        const VkGraphicsPipelineCreateInfo infos[2] = {base.info, derived.info};
        VkPipeline out[2];
        OK(create(2, infos, nullptr, out));
        CHECK(out[0] && out[1]);
        destroy_all(out, 2);
    }
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
}

static VkPipelineInfoKHR pipeline_info(VkPipeline pipeline)
{
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = pipeline;
    return info;
}

static void test_executable_properties()
{
    Device d = make_device(EXECUTABLES, EXECUTABLES);
    Objects o = make_objects(d);
    // No capture flag is needed for this query.
    const VkPipeline pipeline = make_pipeline(o, variant_a);
    const VkPipelineInfoKHR info = pipeline_info(pipeline);
    uint32_t count = 0xabab;
    OK(d.vkGetPipelineExecutablePropertiesKHR(d.handle, &info, &count, nullptr));
    CHECK(count == 2);
    for (uint32_t capacity = 0; capacity <= 4; ++capacity) {
        VkPipelineExecutablePropertiesKHR out[4];
        std::memset(out, 0x5a, sizeof(out));
        for (auto &item : out) {
            item.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
            item.pNext = nullptr;
        }
        uint32_t written = capacity;
        const VkResult result = d.vkGetPipelineExecutablePropertiesKHR(d.handle, &info,
            &written, out);
        CHECK(result == (capacity < 2 ? VK_INCOMPLETE : VK_SUCCESS));
        CHECK(written == (capacity < 2 ? capacity : 2));
        for (uint32_t i = 0; i < 4; ++i) {
            CHECK(out[i].sType == VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR);
            CHECK(out[i].pNext == nullptr);
            if (i >= written) {
                CHECK(out[i].stages == 0x5a5a5a5au && out[i].subgroupSize == 0x5a5a5a5au);
                continue;
            }
            CHECK(out[i].stages == (i == 0 ? VkShaderStageFlags{VK_SHADER_STAGE_VERTEX_BIT} :
                VkShaderStageFlags{VK_SHADER_STAGE_FRAGMENT_BIT}));
            CHECK(terminated_text(out[i].name, sizeof(out[i].name)));
            CHECK(terminated_text(out[i].description, sizeof(out[i].description)));
            // The warp size of this GPU family; a constant, not a measurement.
            CHECK(out[i].subgroupSize == 32);
        }
        if (written == 2) CHECK(std::strcmp(out[0].name, out[1].name));
    }
    d.vkDestroyPipeline(d.handle, pipeline, nullptr);
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
}

static void check_statistics(const Objects &o, VkPipeline pipeline, const Expected *expected,
    const char *label, uint32_t executables = 2)
{
    for (uint32_t index = 0; index < executables; ++index) {
        VkPipelineExecutableInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        info.pipeline = pipeline;
        info.executableIndex = index;
        uint32_t count = 0xabab;
        OK(o.d.vkGetPipelineExecutableStatisticsKHR(o.d.handle, &info, &count, nullptr));
        CHECK(count == 3);
        for (uint32_t capacity = 0; capacity <= 4; ++capacity) {
            VkPipelineExecutableStatisticKHR out[4];
            std::memset(out, 0x5a, sizeof(out));
            for (auto &item : out) {
                item.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
                item.pNext = nullptr;
            }
            uint32_t written = capacity;
            const VkResult result = o.d.vkGetPipelineExecutableStatisticsKHR(o.d.handle, &info,
                &written, out);
            CHECK(result == (capacity < 3 ? VK_INCOMPLETE : VK_SUCCESS));
            CHECK(written == (capacity < 3 ? capacity : 3));
            for (uint32_t i = 0; i < 4; ++i) {
                CHECK(out[i].sType == VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR);
                CHECK(out[i].pNext == nullptr);
                if (i >= written) {
                    CHECK(static_cast<unsigned char>(out[i].name[0]) == 0x5a);
                    continue;
                }
                CHECK(terminated_text(out[i].name, sizeof(out[i].name)));
                CHECK(terminated_text(out[i].description, sizeof(out[i].description)));
                CHECK(out[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR);
                const uint64_t values[3] = {expected[index].gprs,
                    expected[index].code.size(), expected[index].local_bytes};
                static const char *const names[3] = {"Register count", "Code size",
                    "Local memory size"};
                CHECK(!std::strcmp(out[i].name, names[i]));
                CHECK(out[i].value.u64 == values[i]);
            }
        }
        std::printf("%s executable %u: registers %u, code %u bytes, local %u bytes\n", label,
            index, expected[index].gprs, static_cast<unsigned>(expected[index].code.size()),
            expected[index].local_bytes);
    }
}

static void test_statistics()
{
    Device d = make_device(EXECUTABLES, EXECUTABLES);
    Objects o = make_objects(d);
    Expected a[2], b[2], c[2];
    compile_expected(variant_a, a);
    compile_expected(variant_b, b);
    compile_expected(variant_c, c);
    // The expectations must separate the variants, or a constant would pass.
    CHECK(a[0].code != b[0].code && a[1].code != c[1].code);
    CHECK(a[0].code.size() != b[0].code.size() || a[0].gprs != b[0].gprs);
    CHECK(a[0].code != a[1].code);
    const VkPipelineCreateFlags flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    const VkPipeline pipelines[3] = {make_pipeline(o, variant_a, flags),
        make_pipeline(o, variant_b, flags), make_pipeline(o, variant_c, flags)};
    check_statistics(o, pipelines[0], a, "A");
    check_statistics(o, pipelines[1], b, "B");
    check_statistics(o, pipelines[2], c, "C");
    check_statistics(o, pipelines[0], a, "A again");
    for (auto pipeline : pipelines) d.vkDestroyPipeline(d.handle, pipeline, nullptr);
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
}

static void check_representations(const Objects &o, VkPipeline pipeline,
    const Expected *expected, uint32_t executables = 2)
{
    for (uint32_t index = 0; index < executables; ++index) {
        VkPipelineExecutableInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        info.pipeline = pipeline;
        info.executableIndex = index;
        const Bytes &code = expected[index].code;
        uint32_t count = 0xabab;
        const auto query = o.d.vkGetPipelineExecutableInternalRepresentationsKHR;
        OK(query(o.d.handle, &info, &count, nullptr));
        CHECK(count == 1);
        VkPipelineExecutableInternalRepresentationKHR item{
            VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR};
        // No room for the representation at all.
        count = 0;
        item.dataSize = 0xabab;
        CHECK(query(o.d.handle, &info, &count, &item) == VK_INCOMPLETE);
        CHECK(count == 0 && item.dataSize == 0xabab);
        // pData null: the size.
        count = 1;
        item.pData = nullptr;
        item.dataSize = 0;
        item.isText = 0xabab;
        OK(query(o.d.handle, &info, &count, &item));
        CHECK(count == 1 && item.dataSize == code.size() && item.isText == VK_FALSE);
        CHECK(item.sType == VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR);
        CHECK(item.pNext == nullptr);
        CHECK(terminated_text(item.name, sizeof(item.name)));
        CHECK(terminated_text(item.description, sizeof(item.description)));
        // Exact, larger and shorter buffers.
        const size_t sizes[] = {code.size(), code.size() + 64, code.size() - 1, code.size() / 2,
            1, 0};
        for (size_t size : sizes) {
            Bytes data(code.size() + 128, 0x5a);
            item.pData = data.data();
            item.dataSize = size;
            count = 4;
            const VkResult result = query(o.d.handle, &info, &count, &item);
            const bool short_buffer = size < code.size();
            CHECK(result == (short_buffer ? VK_INCOMPLETE : VK_SUCCESS));
            CHECK(count == 1);
            const size_t written = short_buffer ? size : code.size();
            CHECK(item.dataSize == written);
            CHECK(!std::memcmp(data.data(), code.data(), written));
            for (size_t i = written; i < data.size(); ++i) CHECK(data[i] == 0x5a);
        }
    }
}

static void test_internal_representations()
{
    Device d = make_device(EXECUTABLES, EXECUTABLES);
    Objects o = make_objects(d);
    Expected a[2], b[2];
    compile_expected(variant_a, a);
    compile_expected(variant_b, b);
    const VkPipelineCreateFlags flags =
        VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    const VkPipeline first = make_pipeline(o, variant_a, flags);
    const VkPipeline second = make_pipeline(o, variant_b, flags |
        VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR);
    // The machine code belongs to the pipeline: it must survive the modules,
    // the layout and the render pass it was created from.
    destroy_objects(o);
    check_representations(o, first, a);
    check_representations(o, second, b);
    check_statistics(o, second, b, "B (both captures)");
    d.vkDestroyPipeline(d.handle, first, nullptr);
    check_representations(o, second, b);
    d.vkDestroyPipeline(d.handle, second, nullptr);
    d.vkDestroyDevice(d.handle, nullptr);
}

// Every allocation of a capturing pipeline can fail, without a leak.
static void test_host_memory()
{
    Device d = make_device(ALL, ALL);
    Objects o = make_objects(d);
    PipelineDescription description;
    description.fill(o, variant_a, VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR |
        VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR);
    long points = 0;
    for (;; ++points) {
        CHECK(points < 16);
        Tracker tracker;
        tracker.fail_after = points;
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        const long live = fixture::allocations_created - fixture::allocations_destroyed;
#endif
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkResult result = d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1,
            &description.info, &tracker.callbacks, &pipeline);
        if (result == VK_SUCCESS) {
            CHECK(pipeline && !tracker.failed && tracker.live == points);
            d.vkDestroyPipeline(d.handle, pipeline, &tracker.callbacks);
            CHECK(tracker.live == 0);
            break;
        }
        CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && !pipeline && tracker.failed == 1);
        CHECK(tracker.live == 0);
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        CHECK(fixture::allocations_created - fixture::allocations_destroyed == live);
#endif
    }
    // The object and one copy of the code for each of the two executables.
    CHECK(points == 3);
    // A pipeline that captures nothing keeps no copy.
    {
        Tracker tracker;
        VkPipeline pipeline = make_pipeline(o, variant_a, 0, VK_NULL_HANDLE, &tracker.callbacks);
        CHECK(tracker.live == 1);
        d.vkDestroyPipeline(d.handle, pipeline, &tracker.callbacks);
        CHECK(tracker.live == 0);
    }
    std::printf("capturing pipeline: %ld allocation points failed and recovered\n", points);
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
}

typedef std::vector<uint8_t> Uuid;

static Uuid properties_identifier(const Device &d, VkPipeline pipeline)
{
    const VkPipelineInfoEXT info = pipeline_info(pipeline);
    struct { VkPipelinePropertiesIdentifierEXT value; uint8_t guard[16]; } out{};
    out.value.sType = VK_STRUCTURE_TYPE_PIPELINE_PROPERTIES_IDENTIFIER_EXT;
    std::memset(out.value.pipelineIdentifier, 0x5a, VK_UUID_SIZE);
    std::memset(out.guard, 0xa5, sizeof(out.guard));
    OK(d.vkGetPipelinePropertiesEXT(d.handle, &info,
        reinterpret_cast<VkBaseOutStructure *>(&out.value)));
    CHECK(out.value.sType == VK_STRUCTURE_TYPE_PIPELINE_PROPERTIES_IDENTIFIER_EXT);
    CHECK(out.value.pNext == nullptr);
    for (uint8_t byte : out.guard) CHECK(byte == 0xa5);
    const Uuid id(out.value.pipelineIdentifier, out.value.pipelineIdentifier + VK_UUID_SIZE);
    CHECK(id != Uuid(VK_UUID_SIZE, 0x5a) && id != Uuid(VK_UUID_SIZE, 0));
    return id;
}

// Dynamic viewport and scissor exist only in the extended graphics profile,
// which the format query shows as a 1024x1024 color attachment.
static bool dynamic_state_profile()
{
    const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance.handle, "vkGetPhysicalDeviceImageFormatProperties"));
    CHECK(query);
    VkImageFormatProperties properties{};
    OK(query(instance.physical, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0, &properties));
    return properties.maxExtent.width >= 1024;
}

// The layout is part of the pipeline: pipelines that differ only in it have
// different identifiers. None of the shaders reads a resource.
static void check_layout_identifiers(const Objects &o, const Uuid &plain)
{
    const Device &d = o.d;
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    VkDescriptorSetLayout sets[3]{};
    for (int i = 0; i < 3; ++i) {
        VkDescriptorSetLayoutCreateInfo info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.bindingCount = 1;
        info.pBindings = &binding;
        VkDescriptorSetLayoutBinding changed = binding;
        if (i == 1) changed.binding = 1;
        if (i == 2) changed.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        info.pBindings = &changed;
        OK(d.vkCreateDescriptorSetLayout(d.handle, &info, nullptr, &sets[i]));
    }
    const VkPushConstantRange vertex16{VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
    const VkPushConstantRange vertex32{VK_SHADER_STAGE_VERTEX_BIT, 0, 32};
    const VkPushConstantRange vertex_at16{VK_SHADER_STAGE_VERTEX_BIT, 16, 16};
    const VkPushConstantRange fragment16{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    const VkPushConstantRange forward[2] = {vertex16, fragment16};
    const VkPushConstantRange backward[2] = {fragment16, vertex16};
    struct Shape { int set; const VkPushConstantRange *ranges; uint32_t count; };
    // The last two declare the same ranges in either order.
    const Shape shapes[] = {{-1, &vertex16, 1}, {-1, &vertex32, 1}, {-1, &vertex_at16, 1},
        {-1, &fragment16, 1}, {0, nullptr, 0}, {1, nullptr, 0}, {2, nullptr, 0},
        {-1, forward, 2}, {-1, backward, 2}};
    std::vector<Uuid> seen{plain};
    const int total = static_cast<int>(sizeof(shapes) / sizeof(shapes[0]));
    for (int i = 0; i < total; ++i) {
        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        if (shapes[i].set >= 0) {
            info.setLayoutCount = 1;
            info.pSetLayouts = &sets[shapes[i].set];
        }
        info.pushConstantRangeCount = shapes[i].count;
        info.pPushConstantRanges = shapes[i].ranges;
        Objects shaped = o;
        OK(d.vkCreatePipelineLayout(d.handle, &info, nullptr, &shaped.layout));
        const VkPipeline pipeline = make_pipeline(shaped, variant_a);
        const Uuid id = properties_identifier(d, pipeline);
        if (i + 1 < total) {
            for (const Uuid &other : seen) CHECK(id != other);
            seen.push_back(id);
        } else {
            CHECK(id == seen.back());
        }
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        d.vkDestroyPipelineLayout(d.handle, shaped.layout, nullptr);
    }
    for (auto set : sets) d.vkDestroyDescriptorSetLayout(d.handle, set, nullptr);
    std::printf("pipeline layouts told apart: %d\n", total - 1);
}

#ifdef OSVGPU_INTROSPECTION_FIXTURE
static void check_depth_identifiers(const Objects &o, const Uuid &color_only)
{
    const Device &d = o.d;
    const VkAttachmentDescription attachments[] = {
        {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        {0, VK_FORMAT_D16_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
    };
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass{0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, nullptr,
        1, &color, nullptr, &depth, 0, nullptr};
    const VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr,
        0, 2, attachments, 1, &subpass, 0, nullptr};
    VkRenderPass pass = VK_NULL_HANDLE;
    OK(d.vkCreateRenderPass(d.handle, &pass_info, nullptr, &pass));

    PipelineDescription desc;
    desc.fill(o, variant_a, 0);
    desc.info.renderPass = pass;
    VkPipelineDepthStencilStateCreateInfo state{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    desc.info.pDepthStencilState = &state;
    const auto identifier = [&]() {
        VkPipeline pipeline = VK_NULL_HANDLE;
        OK(d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1, &desc.info,
            nullptr, &pipeline));
        const Uuid id = properties_identifier(d, pipeline);
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        return id;
    };
    const Uuid disabled = identifier();
    CHECK(disabled != color_only);
    state.depthTestEnable = VK_TRUE;
    state.depthCompareOp = VK_COMPARE_OP_LESS;
    const Uuid less = identifier();
    CHECK(less != disabled);
    state.depthWriteEnable = VK_TRUE;
    const Uuid write = identifier();
    CHECK(write != less);
    state.depthCompareOp = VK_COMPARE_OP_GREATER;
    CHECK(identifier() != write);
    state.depthCompareOp = VK_COMPARE_OP_LESS;
    CHECK(identifier() == write);
    desc.blend_attachment.colorWriteMask &= ~VK_COLOR_COMPONENT_R_BIT;
    CHECK(identifier() != write);
    desc.blend_attachment.colorWriteMask |= VK_COLOR_COMPONENT_R_BIT;
    const VkSampleMask no_samples = 0;
    desc.multisample.pSampleMask = &no_samples;
    CHECK(identifier() != write);
    desc.multisample.pSampleMask = nullptr;
    CHECK(identifier() == write);
    VkBool32 color_enabled = VK_FALSE;
    VkPipelineColorWriteCreateInfoEXT color_write{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_WRITE_CREATE_INFO_EXT};
    color_write.attachmentCount = 1;
    color_write.pColorWriteEnables = &color_enabled;
    desc.blend.pNext = &color_write;
    CHECK(identifier() != write);
    color_enabled = VK_TRUE;
    CHECK(identifier() == write);
    std::puts("PASS shared introspection/color-write device chain and D16 fragment state");
    if (fixture::raster_output) {
        auto &bias = desc.rasterization;
        bias.depthBiasConstantFactor = 32768.0f;
        CHECK(identifier() == write);
        bias.depthBiasEnable = VK_TRUE;
        const Uuid biased = identifier();
        CHECK(biased != write);
        bias.depthBiasConstantFactor = 1.0f;
        CHECK(identifier() != biased);
        bias.depthBiasConstantFactor = 32768.0f;
        bias.depthBiasSlopeFactor = -0.0f;
        CHECK(identifier() == biased);
        bias.depthBiasSlopeFactor = 1.0f;
        CHECK(identifier() != biased);
        state.depthTestEnable = VK_FALSE;
        CHECK(identifier() == disabled);
        state.depthTestEnable = VK_TRUE;

        const VkDynamicState dynamic_states[] = {
            VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_BIAS};
        desc.info.pDynamicState = &desc.dynamic;
        desc.dynamic.dynamicStateCount = 1;
        desc.dynamic.pDynamicStates = dynamic_states;
        const Uuid dynamic_enable = identifier();
        CHECK(dynamic_enable != biased && dynamic_enable != write);
        bias.depthBiasEnable = VK_FALSE;
        CHECK(identifier() == dynamic_enable);
        bias.depthBiasSlopeFactor = 0.0f;
        CHECK(identifier() != dynamic_enable);

        desc.dynamic.dynamicStateCount = 2;
        const Uuid both_dynamic = identifier();
        CHECK(both_dynamic != dynamic_enable);
        bias.depthBiasEnable = VK_TRUE;
        bias.depthBiasConstantFactor = 2.0f;
        CHECK(identifier() == both_dynamic);

        desc.dynamic.dynamicStateCount = 1;
        desc.dynamic.pDynamicStates = dynamic_states + 1;
        const Uuid dynamic_factors = identifier();
        CHECK(dynamic_factors != both_dynamic && dynamic_factors != biased);
        bias.depthBiasConstantFactor = 32768.0f;
        CHECK(identifier() == dynamic_factors);
        std::puts("PASS D16 baked bias and dynamic bias declarations affect pipeline identifiers");
    }
    d.vkDestroyRenderPass(d.handle, pass, nullptr);
    std::puts("PASS D16 depth attachment, compare and write state affect pipeline identifiers");
}
#endif

#ifdef OSVGPU_INTROSPECTION_FIXTURE
static Uuid check_raster_output_identifiers(const Objects &o)
{
    const Device &d = o.d;
    PipelineDescription desc;
    desc.fill(o, variant_a, 0);
    const auto identifier = [&]() {
        VkPipeline pipeline = VK_NULL_HANDLE;
        OK(d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1, &desc.info, nullptr, &pipeline));
        const Uuid id = properties_identifier(d, pipeline);
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        return id;
    };

    const Uuid ordinary = identifier();
    desc.rasterization.cullMode = VK_CULL_MODE_BACK_BIT;
    const Uuid culled = identifier();
    CHECK(culled != ordinary);
    desc.rasterization.frontFace = VK_FRONT_FACE_CLOCKWISE;
    CHECK(identifier() != culled);
    desc.rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;

    const VkDynamicState cull = VK_DYNAMIC_STATE_CULL_MODE_EXT;
    desc.dynamic.dynamicStateCount = 1;
    desc.dynamic.pDynamicStates = &cull;
    desc.info.pDynamicState = &desc.dynamic;
    const Uuid dynamic_cull = identifier();
    CHECK(dynamic_cull != culled);
    desc.rasterization.cullMode = VK_CULL_MODE_NONE;
    CHECK(identifier() == dynamic_cull);
    desc.info.pDynamicState = nullptr;
    CHECK(identifier() == ordinary);

    // These ranges have the same rounded viewport scale and offset, but
    // their lower depth clamp bounds differ.
    desc.view.minDepth = 1.0f;
    desc.view.maxDepth = 0.0f;
    const Uuid reversed_depth = identifier();
    desc.view.maxDepth = 0x1p-26f;
    CHECK(identifier() != reversed_depth);
    desc.view.minDepth = 0.0f;
    desc.view.maxDepth = 1.0f;

    desc.binding.stride = 12;
    CHECK(identifier() != ordinary);
    desc.binding.stride = 16;
    desc.assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    const Uuid strip = identifier();
    CHECK(strip != ordinary);
    desc.assembly.primitiveRestartEnable = VK_TRUE;
    CHECK(identifier() != strip);
    desc.assembly.primitiveRestartEnable = VK_FALSE;
    desc.assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    desc.blend_attachment.blendEnable = VK_TRUE;
    desc.blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR;
    desc.blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    const Uuid blended = identifier();
    CHECK(blended != ordinary);
    desc.blend.blendConstants[0] = 0.5f;
    CHECK(identifier() != blended);
    desc.blend_attachment.blendEnable = VK_FALSE;
    CHECK(identifier() == ordinary);

    desc.rasterization.rasterizerDiscardEnable = VK_TRUE;
    desc.info.stageCount = 1;
    desc.info.pViewportState = nullptr;
    desc.info.pMultisampleState = nullptr;
    desc.info.pColorBlendState = nullptr;
    VkPipeline pipeline = VK_NULL_HANDLE;
    OK(d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1, &desc.info, nullptr, &pipeline));
    const Uuid discarded = properties_identifier(d, pipeline);
    CHECK(discarded != ordinary && discarded != culled);
    const VkPipelineInfoKHR info = pipeline_info(pipeline);
    uint32_t executable_count = 7;
    OK(d.vkGetPipelineExecutablePropertiesKHR(d.handle, &info, &executable_count, nullptr));
    CHECK(executable_count == 0);
    d.vkDestroyPipeline(d.handle, pipeline, nullptr);
    // The registry rejects a destroyed pipeline even when the output type
    // is correct.
    VkPipelinePropertiesIdentifierEXT invalid{VK_STRUCTURE_TYPE_PIPELINE_PROPERTIES_IDENTIFIER_EXT};
    CHECK(d.vkGetPipelinePropertiesEXT(d.handle, &info,
        reinterpret_cast<VkBaseOutStructure *>(&invalid)) == VK_ERROR_UNKNOWN);

    desc.info.stageCount = 2;
    desc.info.pViewportState = &desc.viewport;
    desc.info.pMultisampleState = &desc.multisample;
    desc.info.pColorBlendState = &desc.blend;
    desc.rasterization.cullMode = VK_CULL_MODE_BACK_BIT;
    desc.view.width += 4;
    CHECK(identifier() == discarded);
    desc.stages[0].pName = variant_b.vertex_entry;
    CHECK(identifier() != discarded);
    return discarded;
}
#endif

static void test_pipeline_properties()
{
    const Variant *variants[5] = {&variant_a, &variant_b, &variant_c, &variant_d, &variant_e};
    const int total = dynamic_state_profile() ? 5 : 4;
    std::printf("dynamic viewport/scissor variant: %s\n", total == 5 ? "tested" : "not offered");
    std::vector<Uuid> first;
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    Uuid first_discard;
#endif
    for (int round = 0; round < 2; ++round) {
        // Second round: another device and new module, layout and pass objects,
        // and the pipelines created in the opposite order.
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        VkDevice handle = VK_NULL_HANDLE;
        const int extensions = fixture::raster_output ? PROPERTIES | EXECUTABLES : PROPERTIES;
        OK(try_create_device(extensions, extensions, true, &handle, true, fixture::raster_output));
        Device d = load_device(handle, extensions);
#else
        Device d = make_device(PROPERTIES, PROPERTIES);
#endif
        Objects o = make_objects(d);
        VkPipeline pipelines[5]{};
        for (int i = 0; i < total; ++i) {
            const int at = round ? total - 1 - i : i;
            pipelines[at] = make_pipeline(o, *variants[at]);
        }
        for (int i = 0; i < total; ++i) {
            const Uuid id = properties_identifier(d, pipelines[i]);
            CHECK(properties_identifier(d, pipelines[i]) == id);
            if (!round) {
                // A, B and C differ in shader code. D differs from A only in
                // static viewport state, which this driver bakes in; E makes
                // that state dynamic.
                for (const Uuid &other : first) CHECK(id != other);
                first.push_back(id);
                std::printf("pipeline %s identifier %s\n", variants[i]->label,
                    hex(id.data(), id.size()).c_str());
            } else {
                CHECK(id == first[i]);
            }
        }
        const VkPipeline twin = make_pipeline(o, variant_a);
        CHECK(twin != pipelines[0] && properties_identifier(d, twin) == first[0]);
        d.vkDestroyPipeline(d.handle, twin, nullptr);
        if (resource_layouts) check_layout_identifiers(o, first[0]);
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        if (!round) check_depth_identifiers(o, first[0]);
        if (fixture::raster_output) {
            const Uuid discard = check_raster_output_identifiers(o);
            if (round) CHECK(discard == first_discard);
            else first_discard = discard;
        }
#endif
        for (auto pipeline : pipelines) d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        destroy_objects(o);
        d.vkDestroyDevice(d.handle, nullptr);
    }
}

// Queries of long-lived objects while another thread creates and destroys
// pipelines and modules on the same device.
struct Churn {
    const Objects *objects;
    volatile LONG stop;
    long rounds;
};

static DWORD WINAPI churn_thread(void *raw)
{
    auto &churn = *static_cast<Churn *>(raw);
    const Device &d = churn.objects->d;
    while (!InterlockedCompareExchange(&churn.stop, 0, 0)) {
        const VkShaderModuleCreateInfo info = module_info(fragment_words);
        VkShaderModule module = VK_NULL_HANDLE;
        if (d.vkCreateShaderModule(d.handle, &info, nullptr, &module) != VK_SUCCESS) return 1;
        PipelineDescription description;
        description.fill(*churn.objects, variant_b,
            VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR);
        VkPipeline pipeline = VK_NULL_HANDLE;
        if (d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1, &description.info, nullptr,
                &pipeline) != VK_SUCCESS) return 1;
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        d.vkDestroyShaderModule(d.handle, module, nullptr);
        ++churn.rounds;
    }
    return 0;
}

static void test_threads()
{
    Device d = make_device(ALL, ALL);
    Objects o = make_objects(d);
    Expected a[2];
    compile_expected(variant_a, a);
    const VkPipeline pipeline = make_pipeline(o, variant_a,
        VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR);
    const Uuid id = properties_identifier(d, pipeline);
    const Identifier module = identifier_of_module(d, o.vertex);
    Churn churn{&o, 0, 0};
    const HANDLE thread = CreateThread(nullptr, 0, churn_thread, &churn, 0, nullptr);
    CHECK(thread);
    const ULONGLONG start = GetTickCount64();
    long iterations = 0;
    while (iterations < 40 || (GetTickCount64() - start < 1500 && iterations < 4000)) {
        VkPipelineExecutableInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        info.pipeline = pipeline;
        Bytes data(a[0].code.size());
        VkPipelineExecutableInternalRepresentationKHR item{
            VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR};
        item.pData = data.data();
        item.dataSize = data.size();
        uint32_t count = 1;
        OK(d.vkGetPipelineExecutableInternalRepresentationsKHR(d.handle, &info, &count, &item));
        CHECK(data == a[0].code);
        CHECK(properties_identifier(d, pipeline) == id);
        CHECK(identifier_of_module(d, o.vertex) == module);
        ++iterations;
        SwitchToThread();
    }
    InterlockedExchange(&churn.stop, 1);
    CHECK(WaitForSingleObject(thread, 60000) == WAIT_OBJECT_0);
    DWORD code = 1;
    CHECK(GetExitCodeThread(thread, &code) && code == 0 && churn.rounds > 0);
    CloseHandle(thread);
    std::printf("threads: %ld query iterations beside %ld create/destroy rounds\n", iterations,
        churn.rounds);
    d.vkDestroyPipeline(d.handle, pipeline, nullptr);
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
}

// ---------------------------------------------------------------------------
// Compute pipelines, on a queue family that has both graphics and compute. The
// shader is tests/spirv/compute.spvasm, the one compute program this driver's
// compute profile admits.

struct ComputeObjects {
    Device d;
    VkShaderModule module = VK_NULL_HANDLE;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

static ComputeObjects make_compute_objects(const Device &d, const Words &words)
{
    ComputeObjects o;
    o.d = d;
    const VkShaderModuleCreateInfo shader = module_info(words);
    OK(d.vkCreateShaderModule(d.handle, &shader, nullptr, &o.module));
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = 1;
    set.pBindings = &binding;
    OK(d.vkCreateDescriptorSetLayout(d.handle, &set, nullptr, &o.set));
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &o.set;
    OK(d.vkCreatePipelineLayout(d.handle, &layout, nullptr, &o.layout));
    return o;
}

static void destroy_compute_objects(ComputeObjects &o)
{
    o.d.vkDestroyPipelineLayout(o.d.handle, o.layout, nullptr);
    o.d.vkDestroyDescriptorSetLayout(o.d.handle, o.set, nullptr);
    o.d.vkDestroyShaderModule(o.d.handle, o.module, nullptr);
}

static VkComputePipelineCreateInfo compute_info(const ComputeObjects &o,
    VkPipelineCreateFlags flags = 0)
{
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.flags = flags;
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = o.module;
    info.stage.pName = "writeResult";
    info.layout = o.layout;
    info.basePipelineIndex = -1;
    return info;
}

static VkPipeline make_compute_pipeline(const ComputeObjects &o,
    VkPipelineCreateFlags flags = 0, const VkAllocationCallbacks *allocator = nullptr,
    VkPipelineCache cache = VK_NULL_HANDLE)
{
    const VkComputePipelineCreateInfo info = compute_info(o, flags);
    VkPipeline pipeline = VK_NULL_HANDLE;
    OK(o.d.vkCreateComputePipelines(o.d.handle, cache, 1, &info, allocator, &pipeline));
    CHECK(pipeline);
    return pipeline;
}

static Expected compile_expected_compute(const Words &words)
{
    using compile_fn = int (*)(const osvgpu_spirv_request *, osvgpu_spirv_compute *, char *,
        uint32_t);
    const auto compile_address = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_compute");
    const auto free_address = GetProcAddress(compiler, "osvgpu_compiler_free");
    compile_fn compile;
    osvgpu_compiler_free_fn release;
    std::memcpy(&compile, &compile_address, sizeof(compile));
    std::memcpy(&release, &free_address, sizeof(release));
    CHECK(compile && release);
    const osvgpu_spirv_request request{sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
        OSVGPU_SPIRV_COMPUTE, 89, static_cast<uint32_t>(words.size()), 11, words.data(),
        "writeResult"};
    osvgpu_spirv_compute compiled{};
    compiled.program.size = sizeof(compiled.program);
    compiled.program.abi = OSVGPU_COMPILER_ABI;
    char error[256]{};
    const int status = compile(&request, &compiled, error, sizeof(error));
    if (status) std::printf("compute oracle: status %d %s\n", status, error);
    CHECK(!status);
    CHECK(compiled.program.code && compiled.program.code_bytes && compiled.program.gprs);
    const auto *code = static_cast<const unsigned char *>(compiled.program.code);
    const Expected out{compiled.program.gprs, compiled.program.local_bytes,
        Bytes(code, code + compiled.program.code_bytes)};
    release(&compiled.program);
    return out;
}

static void test_compute()
{
    if (!compute_family) {
        std::puts("compute: the queue family has no compute support; nothing tested");
        return;
    }
    // The same program with the operands of its addition exchanged: another
    // module that compiles to the same code. (The profile is a closed sequence
    // of instructions, so a no-operation would not be admitted.)
    Words other_words = compute_words;
    const size_t add = instruction_at(other_words, 128 /* OpIAdd */, false);
    std::swap(other_words[add + 3], other_words[add + 4]);
    CHECK(other_words != compute_words);
    dump_module("compute-variant", 0, other_words);
    const Expected expected = compile_expected_compute(compute_words);
    CHECK(compile_expected_compute(other_words).code == expected.code);
    Device d = make_device(ALL, ALL);
    ComputeObjects o = make_compute_objects(d, compute_words);
    const VkPipelineCreateFlags fail = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    const VkPipelineCreateFlags early = VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
    const auto create = [&](uint32_t count, const VkComputePipelineCreateInfo *infos,
        const VkAllocationCallbacks *allocator, VkPipeline *out) {
        for (uint32_t i = 0; i < count; ++i) out[i] = poisoned();
        return d.vkCreateComputePipelines(d.handle, VK_NULL_HANDLE, count, infos, allocator, out);
    };
    const auto created = [](VkPipeline pipeline) { return pipeline && pipeline != poisoned(); };
    const auto destroy_all = [&](VkPipeline *pipelines, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) d.vkDestroyPipeline(d.handle, pipelines[i], nullptr);
    };
    // Cache control: a forbidden compile does no work.
    {
        const VkComputePipelineCreateInfo info = compute_info(o, fail);
        Tracker tracker;
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        const long before = fixture::allocations_created;
#endif
        VkPipeline out = VK_NULL_HANDLE;
        CHECK(create(1, &info, &tracker.callbacks, &out) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(!out && tracker.total == 0);
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        CHECK(fixture::allocations_created == before);
#endif
    }
    // A stage by identifier only, then the same legal chain with size 0.
    {
        const Identifier id = identifier_of_module(d, o.module);
        VkPipelineShaderStageModuleIdentifierCreateInfoEXT stage_id{
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT};
        stage_id.identifierSize = id.size;
        stage_id.pIdentifier = id.bytes;
        VkComputePipelineCreateInfo info = compute_info(o, fail);
        info.stage.module = VK_NULL_HANDLE;
        info.stage.pNext = &stage_id;
        VkPipeline out = VK_NULL_HANDLE;
        CHECK(create(1, &info, nullptr, &out) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(!out);
        stage_id.identifierSize = 0;
        stage_id.pIdentifier = nullptr;
        info = compute_info(o);
        info.stage.pNext = &stage_id;
        OK(create(1, &info, nullptr, &out));
        CHECK(created(out));
        d.vkDestroyPipeline(d.handle, out, nullptr);
    }
    // Batches.
    {
        VkComputePipelineCreateInfo infos[3] = {compute_info(o), compute_info(o, fail),
            compute_info(o)};
        VkPipeline out[3];
        CHECK(create(3, infos, nullptr, out) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(created(out[0]) && !out[1] && created(out[2]));
        destroy_all(out, 3);
        infos[1].flags = fail | early;
        CHECK(create(3, infos, nullptr, out) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(created(out[0]) && !out[1] && !out[2]);
        destroy_all(out, 3);
        infos[0].flags = early;
        infos[1].flags = 0;
        OK(create(3, infos, nullptr, out));
        CHECK(created(out[0]) && created(out[1]) && created(out[2]));
        destroy_all(out, 3);
        // An early return after a real allocation failure.
        Tracker tracker;
        tracker.fail_after = 0;
        CHECK(create(3, infos, &tracker.callbacks, out) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(tracker.failed == 1 && !out[0] && !out[1] && !out[2]);
        CHECK(tracker.total == 0 && tracker.live == 0);
        // Without the flag, only the first allocation failing: the others are
        // created. A real error outranks a forbidden compile.
        struct Once {
            static void *VKAPI_CALL allocate(void *context, size_t size, size_t alignment,
                VkSystemAllocationScope scope)
            {
                auto *tracker = static_cast<Tracker *>(context);
                void *memory = Tracker::allocate(context, size, alignment, scope);
                if (!memory) tracker->fail_after = -1;
                return memory;
            }
        };
        VkAllocationCallbacks once = tracker.callbacks;
        once.pfnAllocation = Once::allocate;
        infos[0].flags = 0;
        tracker.fail_after = 0;
        tracker.failed = 0;
        CHECK(create(3, infos, &once, out) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(!out[0] && created(out[1]) && created(out[2]));
        for (auto pipeline : out) d.vkDestroyPipeline(d.handle, pipeline, &once);
        infos[0].flags = fail;
        tracker.fail_after = 0;
        CHECK(create(3, infos, &once, out) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(!out[0] && !out[1] && created(out[2]));
        for (auto pipeline : out) d.vkDestroyPipeline(d.handle, pipeline, &once);
        CHECK(tracker.live == 0);
    }
    // The core 1.0 flags, with both ways of naming a base pipeline.
    {
        VkComputePipelineCreateInfo infos[2] = {compute_info(o,
            VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT |
            VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT),
            compute_info(o, VK_PIPELINE_CREATE_DERIVATIVE_BIT)};
        infos[1].basePipelineIndex = 0;
        VkPipeline out[2];
        OK(create(2, infos, nullptr, out));
        CHECK(created(out[0]) && created(out[1]));
        VkComputePipelineCreateInfo child = compute_info(o, VK_PIPELINE_CREATE_DERIVATIVE_BIT);
        child.basePipelineHandle = out[0];
        VkPipeline derived = VK_NULL_HANDLE;
        OK(create(1, &child, nullptr, &derived));
        CHECK(created(derived));
        d.vkDestroyPipeline(d.handle, derived, nullptr);
        // Without the derivative flag the base fields are ignored, as in a
        // zero-initialized create info.
        for (int with_handle = 0; with_handle < 2; ++with_handle) {
            VkComputePipelineCreateInfo plain = compute_info(o);
            plain.basePipelineIndex = 0;
            plain.basePipelineHandle = with_handle ? out[0] : VK_NULL_HANDLE;
            VkPipeline ignored = VK_NULL_HANDLE;
            OK(create(1, &plain, nullptr, &ignored));
            CHECK(created(ignored));
            d.vkDestroyPipeline(d.handle, ignored, nullptr);
        }
        destroy_all(out, 2);
    }
    // An externally synchronized cache.
    {
        VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        info.flags = VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT;
        VkPipelineCache cache = VK_NULL_HANDLE;
        OK(d.vkCreatePipelineCache(d.handle, &info, nullptr, &cache));
        const VkPipeline pipeline = make_compute_pipeline(o, 0, nullptr, cache);
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        d.vkDestroyPipelineCache(d.handle, cache, nullptr);
    }
    // Every allocation of a capturing pipeline can fail without a leak: the
    // object and one copy of the code.
    const VkPipelineCreateFlags capture = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR |
        VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    {
        const VkComputePipelineCreateInfo info = compute_info(o, capture);
        long points = 0;
        for (;; ++points) {
            CHECK(points < 16);
            Tracker tracker;
            tracker.fail_after = points;
#ifdef OSVGPU_INTROSPECTION_FIXTURE
            const long live = fixture::allocations_created - fixture::allocations_destroyed;
#endif
            VkPipeline pipeline = VK_NULL_HANDLE;
            const VkResult result = d.vkCreateComputePipelines(d.handle, VK_NULL_HANDLE, 1,
                &info, &tracker.callbacks, &pipeline);
            if (result == VK_SUCCESS) {
                CHECK(pipeline && !tracker.failed && tracker.live == points);
                d.vkDestroyPipeline(d.handle, pipeline, &tracker.callbacks);
                CHECK(tracker.live == 0);
                break;
            }
            CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && !pipeline && tracker.failed == 1);
            CHECK(tracker.live == 0);
#ifdef OSVGPU_INTROSPECTION_FIXTURE
            CHECK(fixture::allocations_created - fixture::allocations_destroyed == live);
#endif
        }
        CHECK(points == 2);
    }
    // The queries. The pipeline outlives the objects it was created from.
    const VkPipeline pipeline = make_compute_pipeline(o, capture);
    const VkPipeline twin = make_compute_pipeline(o);
    ComputeObjects changed = make_compute_objects(d, other_words);
    const VkPipeline other = make_compute_pipeline(changed);
    const Identifier module_ids[2] = {identifier_of_module(d, o.module),
        identifier_of_module(d, changed.module)};
    CHECK(module_ids[0] != module_ids[1]);
    destroy_compute_objects(changed);
    destroy_compute_objects(o);
    {
        const VkPipelineInfoKHR info = pipeline_info(pipeline);
        uint32_t count = 0xabab;
        OK(d.vkGetPipelineExecutablePropertiesKHR(d.handle, &info, &count, nullptr));
        CHECK(count == 1);
        for (uint32_t capacity = 0; capacity <= 2; ++capacity) {
            VkPipelineExecutablePropertiesKHR out[2];
            std::memset(out, 0x5a, sizeof(out));
            for (auto &item : out) {
                item.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
                item.pNext = nullptr;
            }
            uint32_t written = capacity;
            CHECK(d.vkGetPipelineExecutablePropertiesKHR(d.handle, &info, &written, out) ==
                (capacity ? VK_SUCCESS : VK_INCOMPLETE));
            CHECK(written == (capacity ? 1u : 0u));
            CHECK(out[1].stages == 0x5a5a5a5au);
            if (!capacity) {
                CHECK(out[0].stages == 0x5a5a5a5au);
                continue;
            }
            CHECK(out[0].stages == VkShaderStageFlags{VK_SHADER_STAGE_COMPUTE_BIT});
            CHECK(!std::strcmp(out[0].name, "Compute shader"));
            CHECK(terminated_text(out[0].description, sizeof(out[0].description)));
            CHECK(out[0].subgroupSize == 32);
        }
    }
    Objects wrapper;
    wrapper.d = d;
    check_statistics(wrapper, pipeline, &expected, "compute", 1);
    check_representations(wrapper, pipeline, &expected, 1);
    const Uuid id = properties_identifier(d, pipeline);
    CHECK(properties_identifier(d, twin) == id);
    CHECK(properties_identifier(d, other) != id);
    std::printf("compute pipeline identifier %s\n", hex(id.data(), id.size()).c_str());
    {
        // Not the identifier of a graphics pipeline on the same device.
        Objects graphics = make_objects(d);
        const VkPipeline drawn = make_pipeline(graphics, variant_a);
        CHECK(properties_identifier(d, drawn) != id);
        d.vkDestroyPipeline(d.handle, drawn, nullptr);
        destroy_objects(graphics);
    }
    d.vkDestroyPipeline(d.handle, pipeline, nullptr);
    d.vkDestroyPipeline(d.handle, twin, nullptr);
    d.vkDestroyPipeline(d.handle, other, nullptr);
    d.vkDestroyDevice(d.handle, nullptr);
    // Another device, new objects: the same identifier.
    Device second = make_device(PROPERTIES, PROPERTIES);
    ComputeObjects again = make_compute_objects(second, compute_words);
    const VkPipeline repeat = make_compute_pipeline(again);
    CHECK(properties_identifier(second, repeat) == id);
    second.vkDestroyPipeline(second.handle, repeat, nullptr);
    destroy_compute_objects(again);
    second.vkDestroyDevice(second.handle, nullptr);
}

#ifdef OSVGPU_INTROSPECTION_FIXTURE
// Invalid requests. They prove nothing about a command and run only offline.
static void test_robustness()
{
    VkDevice handle = VK_NULL_HANDLE;
    CHECK(try_create_device(IDENTIFIERS, 0, false, &handle) == VK_ERROR_EXTENSION_NOT_PRESENT);
    static const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR,
        nullptr, VK_TRUE};
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.pNext = &feature;
    CHECK(vkCreateDevice(instance.physical, &info, nullptr, &handle) ==
        VK_ERROR_FEATURE_NOT_PRESENT);
    // Flags whose extension or feature is off are still refused.
    Device d = make_device(0, 0);
    Objects o = make_objects(d);
    for (VkPipelineCreateFlags flags : {
            VkPipelineCreateFlags{VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR},
            VkPipelineCreateFlags{VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT}}) {
        PipelineDescription description;
        description.fill(o, variant_a, flags);
        VkPipeline pipeline = poisoned();
        CHECK(d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1, &description.info,
            nullptr, &pipeline) == VK_ERROR_FEATURE_NOT_PRESENT);
        CHECK(!pipeline);
    }
    // A pNext chain that loops is refused wherever the walker reads one.
    VkBaseInStructure loop[2]{{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, nullptr},
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, nullptr}};
    loop[0].pNext = &loop[1];
    loop[1].pNext = &loop[0];
    info.pNext = &loop[0];
    CHECK(vkCreateDevice(instance.physical, &info, nullptr, &handle) ==
        VK_ERROR_FEATURE_NOT_PRESENT);
    VkBaseInStructure skipped[]{
        {static_cast<VkStructureType>(0x7ffffffe), nullptr},
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, nullptr}};
    skipped[0].pNext = &skipped[1];
    VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    cache_info.pNext = &skipped[0];
    VkPipelineCache cache = VK_NULL_HANDLE;
    OK(d.vkCreatePipelineCache(d.handle, &cache_info, nullptr, &cache));
    d.vkDestroyPipelineCache(d.handle, cache, nullptr);
    cache_info.pNext = &loop[0];
    CHECK(d.vkCreatePipelineCache(d.handle, &cache_info, nullptr, &cache) ==
        VK_ERROR_INITIALIZATION_FAILED && !cache);
    std::puts("PASS pipeline cache skips unknown and inapplicable structures and refuses cycles");
    for (int where = 0; where < 2; ++where) {
        PipelineDescription description;
        description.fill(o, variant_a, 0);
        const void **next = where ? &description.stages[1].pNext : &description.info.pNext;
        *next = &skipped[0];
        VkPipeline pipeline = VK_NULL_HANDLE;
        OK(d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1, &description.info,
            nullptr, &pipeline));
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        *next = &loop[0];
        pipeline = poisoned();
        CHECK(d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, 1, &description.info,
            nullptr, &pipeline) == VK_ERROR_FEATURE_NOT_PRESENT);
        CHECK(!pipeline);
    }
    if (compute_family) {
        ComputeObjects c = make_compute_objects(d, compute_words);
        for (int where = 0; where < 2; ++where) {
            VkComputePipelineCreateInfo bad = compute_info(c);
            const void **next = where ? &bad.stage.pNext : &bad.pNext;
            *next = &skipped[0];
            VkPipeline pipeline = VK_NULL_HANDLE;
            OK(d.vkCreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &bad, nullptr,
                &pipeline));
            d.vkDestroyPipeline(d.handle, pipeline, nullptr);
            *next = &loop[0];
            pipeline = poisoned();
            CHECK(d.vkCreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &bad, nullptr,
                &pipeline) == VK_ERROR_FEATURE_NOT_PRESENT);
            CHECK(!pipeline);
        }
        // Without the extensions the new flags are refused on compute too.
        const VkComputePipelineCreateInfo bad = compute_info(c,
            VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
        VkPipeline pipeline = poisoned();
        CHECK(d.vkCreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &bad, nullptr,
            &pipeline) == VK_ERROR_FEATURE_NOT_PRESENT);
        CHECK(!pipeline);
        destroy_compute_objects(c);
    }
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
}
#endif

// ---------------------------------------------------------------------------
// VK_KHR_shader_non_semantic_info.
static Words literal_words(const char *text)
{
    Words out((std::strlen(text) + 4) / 4, 0);
    std::memcpy(out.data(), text, std::strlen(text));
    return out;
}

static void append_instruction(Words &out, uint32_t opcode, const Words &operands)
{
    out.push_back(static_cast<uint32_t>(operands.size() + 1) << 16 | opcode);
    out.insert(out.end(), operands.begin(), operands.end());
}

// "plain" with non-semantic content: the extension, an import of "set_name", an
// OpString, a global instruction that names the string, and in every function an
// instruction before OpReturn that names the global one.
static Words annotate(const Words &plain, const char *set_name = "NonSemantic.osvgpu.probe",
    bool declare_extension = true, unsigned *added = nullptr)
{
    Words out(plain.begin(), plain.begin() + 5);
    uint32_t bound = plain[3];
    const uint32_t set = bound++, text = bound++, global = bound++;
    uint32_t void_type = 0;
    bool string_added = false;
    unsigned instructions = 0;
    for (size_t at = 5; at < plain.size();) {
        const uint32_t count = plain[at] >> 16, opcode = plain[at] & 0xffff;
        CHECK(count && at + count <= plain.size());
        // The debug section ends where annotations or types begin.
        if (!string_added && (opcode == 71 || opcode == 72 || (opcode >= 19 && opcode <= 39))) {
            Words operands{text};
            const Words words = literal_words("added by the runner");
            operands.insert(operands.end(), words.begin(), words.end());
            append_instruction(out, 7 /* OpString */, operands);
            string_added = true;
        }
        if (opcode == 253 /* OpReturn */) {
            append_instruction(out, 12 /* OpExtInst */,
                {void_type, bound++, set, 2, global, text});
            ++instructions;
        }
        out.insert(out.end(), plain.begin() + static_cast<std::ptrdiff_t>(at),
            plain.begin() + static_cast<std::ptrdiff_t>(at + count));
        if (opcode == 17 /* OpCapability */) {
            if (declare_extension)
                append_instruction(out, 10 /* OpExtension */,
                    literal_words("SPV_KHR_non_semantic_info"));
            Words operands{set};
            const Words words = literal_words(set_name);
            operands.insert(operands.end(), words.begin(), words.end());
            append_instruction(out, 11 /* OpExtInstImport */, operands);
        }
        if (opcode == 19 /* OpTypeVoid */) {
            void_type = plain[at + 1];
            append_instruction(out, 12, {void_type, global, set, 1, text});
            ++instructions;
        }
        at += count;
    }
    out[3] = bound;
    CHECK(void_type && string_added && instructions >= 2);
    if (added) *added = instructions;
    return out;
}

// Whether the oracle compiler admits "module" as a compute shader.
static bool oracle_admits_compute(const Words &words)
{
    using compile_fn = int (*)(const osvgpu_spirv_request *, osvgpu_spirv_compute *, char *,
        uint32_t);
    const auto compile_address = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_compute");
    const auto free_address = GetProcAddress(compiler, "osvgpu_compiler_free");
    compile_fn compile;
    osvgpu_compiler_free_fn release;
    std::memcpy(&compile, &compile_address, sizeof(compile));
    std::memcpy(&release, &free_address, sizeof(release));
    CHECK(compile && release);
    const osvgpu_spirv_request request{sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
        OSVGPU_SPIRV_COMPUTE, 89, static_cast<uint32_t>(words.size()), 11, words.data(),
        "writeResult"};
    osvgpu_spirv_compute compiled{};
    compiled.program.size = sizeof(compiled.program);
    compiled.program.abi = OSVGPU_COMPILER_ABI;
    char error[256]{};
    const int status = compile(&request, &compiled, error, sizeof(error));
    if (compiled.program.code) release(&compiled.program);
    return !status;
}

// What the group's pipelines rely on, taken from the descriptions that
// make_pipeline() and compute_info() build for it: each must be within what the
// device reports. Called before the group creates its device or any object.
static void check_non_semantic_limits()
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(instance.physical, &properties);
    const VkPhysicalDeviceLimits &limits = properties.limits;
    PipelineDescription description;
    description.fill(Objects{}, variant_a, 0);
    const VkViewport &view = description.view;
    CHECK(description.viewport.viewportCount <= limits.maxViewports);
    CHECK(view.width <= static_cast<float>(limits.maxViewportDimensions[0]) &&
        view.height <= static_cast<float>(limits.maxViewportDimensions[1]));
    CHECK(view.x >= limits.viewportBoundsRange[0] &&
        view.y >= limits.viewportBoundsRange[0] &&
        view.x + view.width <= limits.viewportBoundsRange[1] &&
        view.y + view.height <= limits.viewportBoundsRange[1]);
    const VkVertexInputBindingDescription &binding = description.binding;
    const VkVertexInputAttributeDescription &attribute = description.attribute;
    CHECK(description.input.vertexBindingDescriptionCount <= limits.maxVertexInputBindings &&
        binding.binding < limits.maxVertexInputBindings &&
        binding.stride <= limits.maxVertexInputBindingStride);
    CHECK(description.input.vertexAttributeDescriptionCount <=
            limits.maxVertexInputAttributes &&
        attribute.location < limits.maxVertexInputAttributes &&
        attribute.offset <= limits.maxVertexInputAttributeOffset);
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(instance.physical, attribute.format, &format);
    CHECK(format.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    // make_objects(): one RGBA8 colour attachment, one sample.
    vkGetPhysicalDeviceFormatProperties(instance.physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    CHECK((format.linearTilingFeatures | format.optimalTilingFeatures) &
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    CHECK(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1);
    CHECK(limits.framebufferColorSampleCounts & description.multisample.rasterizationSamples);
    // The vertex shader writes Position and one vec4, which the fragment reads.
    CHECK(limits.maxVertexOutputComponents >= 8 && limits.maxFragmentInputComponents >= 4);
    // compute_words and make_compute_objects(): one storage buffer in one set.
    uint32_t local[3] = {0, 0, 0};
    for (size_t at = 5; at < compute_words.size() && compute_words[at] >> 16;
         at += compute_words[at] >> 16)
        if ((compute_words[at] & 0xffff) == 16 /* OpExecutionMode */ &&
            compute_words[at] >> 16 == 6 && compute_words[at + 2] == 17 /* LocalSize */)
            std::memcpy(local, &compute_words[at + 3], sizeof(local));
    CHECK(local[0] && local[1] && local[2]);
    for (int i = 0; i < 3; ++i) CHECK(local[i] <= limits.maxComputeWorkGroupSize[i]);
    CHECK(local[0] * local[1] * local[2] <= limits.maxComputeWorkGroupInvocations);
    CHECK(limits.maxBoundDescriptorSets >= 1 &&
        limits.maxPerStageDescriptorStorageBuffers >= 1 &&
        limits.maxDescriptorSetStorageBuffers >= 1 && limits.maxPerStageResources >= 1);
    std::printf("non-semantic limits: viewport %gx%g within %ux%u and [%g, %g]; stride %u of "
        "%u, attribute offset %u of %u; local size %ux%ux%u\n", view.width, view.height,
        limits.maxViewportDimensions[0], limits.maxViewportDimensions[1],
        limits.viewportBoundsRange[0], limits.viewportBoundsRange[1], binding.stride,
        limits.maxVertexInputBindingStride, attribute.offset,
        limits.maxVertexInputAttributeOffset, local[0], local[1], local[2]);
}

static void test_non_semantic()
{
    uint32_t total = 0;
    OK(vkEnumerateDeviceExtensionProperties(instance.physical, nullptr, &total, nullptr));
    std::vector<VkExtensionProperties> list(total);
    OK(vkEnumerateDeviceExtensionProperties(instance.physical, nullptr, &total, list.data()));
    int listed = 0;
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName,
                VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME)) {
            ++listed;
            CHECK(item.specVersion == VK_KHR_SHADER_NON_SEMANTIC_INFO_SPEC_VERSION);
        }
    CHECK(listed == 1);
    if (!compute_family) {
        std::puts("non-semantic: the queue family has no compute support; nothing tested");
        return;
    }
    unsigned added_compute = 0, added = 0;
    const Words compute = annotate(compute_words, "NonSemantic.osvgpu.probe", true,
        &added_compute);
    CHECK(oracle_admits_compute(compute_words));
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    // The offline replay links the fixture with whatever compiler it is given.
    if (!oracle_admits_compute(compute)) {
        std::puts("non-semantic: SKIPPED, this compiler predates SPV_KHR_non_semantic_info");
        return;
    }
#endif
    const Words vertex = annotate(vertex_words, "NonSemantic.osvgpu.probe", true, &added);
    const Words fragment = annotate(fragment_words);
    CHECK(vertex.size() > vertex_words.size() && fragment.size() > fragment_words.size());
    dump_module("non-semantic", 0, vertex);
    dump_module("non-semantic", 1, fragment);
    dump_module("non-semantic", 2, compute);

    // What the compiler must reject: any other instruction set, and the import
    // without the extension that SPIR-V 1.0 needs for it.
    CHECK(!oracle_admits_compute(annotate(compute_words, "GLSL.std.450")));
    CHECK(!oracle_admits_compute(annotate(compute_words, "NonSemantic")));
    CHECK(!oracle_admits_compute(annotate(compute_words, "NonSemantic.osvgpu.probe", false)));

    check_non_semantic_limits();
    VkDevice handle = VK_NULL_HANDLE;
    OK(try_create_device(EXECUTABLES, EXECUTABLES, true, &handle, false, false,
        VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME));
    Device d = load_device(handle, EXECUTABLES);
    const VkPipelineCreateFlags capture =
        VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    // Graphics: the driver's machine code for the annotated modules is the
    // compiler's for the plain ones.
    {
        Objects o = make_objects(d);
        d.vkDestroyShaderModule(d.handle, o.vertex, nullptr);
        d.vkDestroyShaderModule(d.handle, o.fragment, nullptr);
        const VkShaderModuleCreateInfo first = module_info(vertex);
        const VkShaderModuleCreateInfo second = module_info(fragment);
        OK(d.vkCreateShaderModule(d.handle, &first, nullptr, &o.vertex));
        OK(d.vkCreateShaderModule(d.handle, &second, nullptr, &o.fragment));
        Expected expected[2];
        compile_expected(variant_a, expected);
        const VkPipeline pipeline = make_pipeline(o, variant_a, capture);
        check_representations(o, pipeline, expected);
        std::printf("graphics: %u non-semantic instructions in the vertex module; machine "
            "code %u + %u bytes equals the plain modules'\n", added,
            static_cast<unsigned>(expected[0].code.size()),
            static_cast<unsigned>(expected[1].code.size()));
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        destroy_objects(o);
    }
    {
        const Expected expected = compile_expected_compute(compute_words);
        ComputeObjects c = make_compute_objects(d, compute);
        const VkPipeline pipeline = make_compute_pipeline(c, capture);
        Objects wrapper;
        wrapper.d = d;
        check_representations(wrapper, pipeline, &expected, 1);
        std::printf("compute: %u non-semantic instructions; machine code %u bytes equals the "
            "plain module's\n", added_compute, static_cast<unsigned>(expected.code.size()));
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        destroy_compute_objects(c);
    }
    d.vkDestroyDevice(d.handle, nullptr);
}

// VK_EXT_pipeline_creation_feedback.
static uint64_t clock_ns()
{
    LARGE_INTEGER now{}, rate{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&rate);
    return static_cast<uint64_t>(static_cast<double>(now.QuadPart) * 1e9 /
        static_cast<double>(rate.QuadPart));
}

// Values the driver must overwrite.
static const VkPipelineCreationFeedback stale{0xffffffffu, ~0ull};

// The feedback of one create info: the whole pipeline and up to two stages.
struct FeedbackRequest {
    VkPipelineCreationFeedback whole = stale, stages[2] = {stale, stale};
    VkPipelineCreationFeedbackCreateInfo info{
        VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    void *chain(uint32_t stage_count, const void *tail = nullptr)
    {
        info.pNext = tail;
        info.pPipelineCreationFeedback = &whole;
        info.pipelineStageCreationFeedbackCount = stage_count;
        info.pPipelineStageCreationFeedbacks = stage_count ? stages : nullptr;
        return &info;
    }
    bool valid() const
    { return whole.flags == VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT && whole.duration; }
    // No feedback for a stage: no flag at all.
    bool no_stage_feedback(uint32_t count) const
    {
        for (uint32_t i = 0; i < count; ++i)
            if (stages[i].flags) return false;
        return true;
    }
};

static void test_creation_feedback()
{
    uint32_t total = 0;
    OK(vkEnumerateDeviceExtensionProperties(instance.physical, nullptr, &total, nullptr));
    std::vector<VkExtensionProperties> list(total);
    OK(vkEnumerateDeviceExtensionProperties(instance.physical, nullptr, &total, list.data()));
    int listed = 0;
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName,
                VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME)) {
            ++listed;
            CHECK(item.specVersion == VK_EXT_PIPELINE_CREATION_FEEDBACK_SPEC_VERSION);
        }
    CHECK(listed == 1);
    VkDevice handle = VK_NULL_HANDLE;
    OK(try_create_device(ALL, ALL, true, &handle, false, false,
        VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME));
    Device d = load_device(handle, ALL);
    Objects o = make_objects(d);
    const auto create = [&](uint32_t count, const VkGraphicsPipelineCreateInfo *infos,
        VkPipeline *out, uint64_t &wall) {
        const uint64_t before = clock_ns();
        const VkResult result = d.vkCreateGraphicsPipelines(d.handle, VK_NULL_HANDLE, count,
            infos, nullptr, out);
        wall = clock_ns() - before;
        return result;
    };

    // One pipeline, with stage entries. The reported time is the compile's: most
    // of the time around the call, and never more than it.
    {
        PipelineDescription description;
        description.fill(o, variant_a, 0);
        FeedbackRequest request;
        description.info.pNext = request.chain(2);
#ifdef OSVGPU_WDDM_FIXTURE
        // Fixture only: an invented structure type is invalid usage. The driver
        // skips it and still reads the feedback structure behind it.
        VkBaseInStructure unknown{static_cast<VkStructureType>(0x7ffffff0), nullptr};
        unknown.pNext = static_cast<const VkBaseInStructure *>(description.info.pNext);
        description.info.pNext = &unknown;
#endif
        VkPipeline pipeline = VK_NULL_HANDLE;
        uint64_t wall = 0;
        OK(create(1, &description.info, &pipeline, wall));
        CHECK(pipeline && request.valid() && request.no_stage_feedback(2));
        CHECK(request.whole.duration <= wall && request.whole.duration >= wall / 2);
        std::printf("graphics feedback: %llu ns of %llu ns around the call\n",
            static_cast<unsigned long long>(request.whole.duration),
            static_cast<unsigned long long>(wall));
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
    }
    // A batch: each entry has its own time and together they fit the call. A
    // count of zero stages needs no stage array; the middle entry asks for none.
    {
        PipelineDescription first, second, third;
        first.fill(o, variant_a, 0);
        second.fill(o, variant_b, 0);
        third.fill(o, variant_c, 0);
        FeedbackRequest one, three;
        first.info.pNext = one.chain(0);
        third.info.pNext = three.chain(2);
        const VkGraphicsPipelineCreateInfo infos[3] = {first.info, second.info, third.info};
        VkPipeline out[3]{};
        uint64_t wall = 0;
        OK(create(3, infos, out, wall));
        CHECK(out[0] && out[1] && out[2] && one.valid() && three.valid() &&
            three.no_stage_feedback(2));
        CHECK(one.stages[0].flags == stale.flags && one.stages[0].duration == stale.duration);
        CHECK(one.whole.duration + three.whole.duration <= wall);
        std::printf("batch feedback: %llu + %llu ns of %llu ns\n",
            static_cast<unsigned long long>(one.whole.duration),
            static_cast<unsigned long long>(three.whole.duration),
            static_cast<unsigned long long>(wall));
        for (VkPipeline pipeline : out) d.vkDestroyPipeline(d.handle, pipeline, nullptr);
    }
    // Early return: the entry after the one that stopped the batch was not
    // attempted, so its stale values become "no feedback".
    {
        PipelineDescription first, second, third;
        first.fill(o, variant_a, 0);
        second.fill(o, variant_b, VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT |
            VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT);
        third.fill(o, variant_c, 0);
        FeedbackRequest a, b, c;
        first.info.pNext = a.chain(2);
        second.info.pNext = b.chain(2);
        third.info.pNext = c.chain(2);
        const VkGraphicsPipelineCreateInfo infos[3] = {first.info, second.info, third.info};
        VkPipeline out[3]{};
        uint64_t wall = 0;
        CHECK(create(3, infos, out, wall) == VK_PIPELINE_COMPILE_REQUIRED);
        CHECK(out[0] && !out[1] && !out[2]);
        CHECK(a.valid() && a.no_stage_feedback(2));
        CHECK(b.no_stage_feedback(2) && b.whole.duration <= wall);
        CHECK(!c.whole.flags && c.no_stage_feedback(2));
        d.vkDestroyPipeline(d.handle, out[0], nullptr);
    }
    if (compute_family) {
        ComputeObjects c = make_compute_objects(d, compute_words);
        VkComputePipelineCreateInfo info = compute_info(c);
        FeedbackRequest request;
        info.pNext = request.chain(1);
        VkPipeline pipeline = VK_NULL_HANDLE;
        const uint64_t before = clock_ns();
        OK(d.vkCreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &info, nullptr,
            &pipeline));
        const uint64_t wall = clock_ns() - before;
        CHECK(pipeline && request.valid() && request.no_stage_feedback(1));
        CHECK(request.whole.duration <= wall && request.whole.duration >= wall / 2);
        std::printf("compute feedback: %llu ns of %llu ns around the call\n",
            static_cast<unsigned long long>(request.whole.duration),
            static_cast<unsigned long long>(wall));
        d.vkDestroyPipeline(d.handle, pipeline, nullptr);
        destroy_compute_objects(c);
    }
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    // Without the extension the structure is left alone (an invalid chain).
    {
        Device plain = make_device(0, 0);
        Objects other = make_objects(plain);
        PipelineDescription description;
        description.fill(other, variant_a, 0);
        FeedbackRequest request;
        description.info.pNext = request.chain(2);
        VkPipeline pipeline = VK_NULL_HANDLE;
        OK(plain.vkCreateGraphicsPipelines(plain.handle, VK_NULL_HANDLE, 1,
            &description.info, nullptr, &pipeline));
        CHECK(request.whole.flags == stale.flags && request.whole.duration == stale.duration);
        CHECK(request.stages[0].flags == stale.flags);
        plain.vkDestroyPipeline(plain.handle, pipeline, nullptr);
        destroy_objects(other);
        plain.vkDestroyDevice(plain.handle, nullptr);
    }
#endif
    destroy_objects(o);
    d.vkDestroyDevice(d.handle, nullptr);
}

struct Group { const char *name; void (*run)(); };
static const Group groups[] = {
    {"discovery", test_discovery},
    {"dispatch", test_dispatch},
    {"module-identifiers", test_module_identifiers},
    {"cache-control", test_cache_control},
    {"creation-feedback", test_creation_feedback},
    {"executable-properties", test_executable_properties},
    {"statistics", test_statistics},
    {"internal-representations", test_internal_representations},
    {"pipeline-properties", test_pipeline_properties},
    {"compute", test_compute},
    {"non-semantic", test_non_semantic},
    {"host-memory", test_host_memory},
    {"threads", test_threads},
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    {"robustness", test_robustness},
#endif
};

// Every other limit and format feature that the pipelines, render pass and
// layouts of a run rely on, taken from the values the helpers use.
static bool pipeline_limits_met(const VkPhysicalDeviceLimits &limits)
{
    const PipelineDescription used;
    float widest = 0; // The widest static viewport of the variants.
    for (const Variant *variant : {&variant_a, &variant_b, &variant_c, &variant_d})
        widest = std::max(widest, variant->viewport_width);
    VkFormatProperties colour{}, position{};
    vkGetPhysicalDeviceFormatProperties(instance.physical, VK_FORMAT_R8G8B8A8_UNORM, &colour);
    vkGetPhysicalDeviceFormatProperties(instance.physical, used.attribute.format, &position);
    std::printf("pipeline limits: colour samples=0x%x attachments=%u fragment outputs=%u "
        "combined=%u features linear=0x%x optimal=0x%x\n", limits.framebufferColorSampleCounts,
        limits.maxColorAttachments, limits.maxFragmentOutputAttachments,
        limits.maxFragmentCombinedOutputResources, colour.linearTilingFeatures,
        colour.optimalTilingFeatures);
    std::printf("pipeline limits: viewport %gx%g at (%g,%g): maxViewports=%u "
        "maxViewportDimensions=%ux%u viewportBoundsRange=[%g,%g]\n", widest, used.view.height,
        used.view.x, used.view.y, limits.maxViewports, limits.maxViewportDimensions[0],
        limits.maxViewportDimensions[1], limits.viewportBoundsRange[0],
        limits.viewportBoundsRange[1]);
    std::printf("pipeline limits: vertex bindings=%u attributes=%u attribute offset=%u "
        "stride=%u buffer features=0x%x; vertex outputs=%u fragment inputs=%u\n",
        limits.maxVertexInputBindings, limits.maxVertexInputAttributes,
        limits.maxVertexInputAttributeOffset, limits.maxVertexInputBindingStride,
        position.bufferFeatures, limits.maxVertexOutputComponents,
        limits.maxFragmentInputComponents);
    bool met = true;
    const auto need = [&](bool enough, const char *what) {
        if (!enough) std::printf("RESULT FAIL %s below what the pipelines use\n", what);
        met = met && enough;
    };
    need(((colour.linearTilingFeatures | colour.optimalTilingFeatures) &
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0, "R8G8B8A8_UNORM colour attachment support");
    need((limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT) != 0,
        "framebufferColorSampleCounts");
    need(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1 &&
        limits.maxFragmentCombinedOutputResources >= 1, "colour attachment limits");
    need(limits.maxViewports >= 1 && widest <= limits.maxViewportDimensions[0] &&
        used.view.height <= limits.maxViewportDimensions[1], "viewport size");
    need(limits.viewportBoundsRange[0] <= std::min(used.view.x, used.view.y) &&
        std::max(used.view.x + widest, used.view.y + used.view.height) <=
            limits.viewportBoundsRange[1], "viewportBoundsRange");
    need((position.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0,
        "vertex format");
    need(used.binding.binding < limits.maxVertexInputBindings &&
        used.attribute.location < limits.maxVertexInputAttributes &&
        used.attribute.offset <= limits.maxVertexInputAttributeOffset &&
        used.binding.stride <= limits.maxVertexInputBindingStride, "vertex input");
    // The vertex stage writes Position and one vec4; the fragment stage reads it.
    need(limits.maxVertexOutputComponents >= 8 && limits.maxFragmentInputComponents >= 4,
        "shader interface");
    if (resource_layouts) {
        // The layout identifiers give one stage one uniform buffer, beside the
        // colour attachment when that stage is the fragment stage.
        need(limits.maxBoundDescriptorSets >= 1 &&
            limits.maxPerStageDescriptorUniformBuffers >= 1 &&
            limits.maxDescriptorSetUniformBuffers >= 1 && limits.maxPerStageResources >= 2,
            "uniform buffer layouts");
    }
    if (compute_family) {
        // compute.spv has local size 1x1x1 and one storage buffer.
        need(limits.maxComputeWorkGroupInvocations >= 1 &&
            limits.maxComputeWorkGroupSize[0] >= 1 && limits.maxComputeWorkGroupSize[1] >= 1 &&
            limits.maxComputeWorkGroupSize[2] >= 1 && limits.maxBoundDescriptorSets >= 1 &&
            limits.maxPerStageDescriptorStorageBuffers >= 1 &&
            limits.maxDescriptorSetStorageBuffers >= 1 && limits.maxPerStageResources >= 1,
            "compute pipeline limits");
    }
    return met;
}

template <typename Function>
static Function export_of(HMODULE module, const char *name)
{
    const FARPROC address = GetProcAddress(module, name);
    CHECK(address);
    Function out;
    std::memcpy(&out, &address, sizeof(out));
    return out;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char *compiler_path = nullptr, *only = nullptr;
    bool require_graphics = false, require_compute = false, require_resources = false;
    std::vector<const char *> positional;
    for (int i = 1; i < argc; ++i) {
        if (!std::strncmp(argv[i], "--compiler=", 11)) compiler_path = argv[i] + 11;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else if (!std::strcmp(argv[i], "--require-graphics")) require_graphics = true;
        else if (!std::strcmp(argv[i], "--require-compute")) require_compute = true;
        else if (!std::strcmp(argv[i], "--require-resources")) require_resources = true;
        else if (!std::strncmp(argv[i], "--dump-modules=", 15)) dump_directory = argv[i] + 15;
#ifdef OSVGPU_INTROSPECTION_FIXTURE
        else if (!std::strcmp(argv[i], "--transfer-only"))
            fixture::graphics = fixture::compute = false;
        else if (!std::strcmp(argv[i], "--no-compute")) fixture::compute = false;
        else if (!std::strcmp(argv[i], "--raster-output")) fixture::raster_output = true;
#endif
        else positional.push_back(argv[i]);
    }
    static VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    static VkDirectDriverLoadingListLUNARG list{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
#ifdef OSVGPU_INTROSPECTION_FIXTURE
    CHECK(positional.size() == 1 && !std::strcmp(positional[0], "fixture") && compiler_path);
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    direct_icd_path = true;
    (void)driver;
    (void)list;
#else
    CHECK(positional.size() >= 2 && compiler_path);
    if (!std::strcmp(positional[0], "icd")) {
        const HMODULE icd = LoadLibraryA(positional[1]);
        CHECK(icd);
        gipa = export_of<PFN_vkGetInstanceProcAddr>(icd, "vk_icdGetInstanceProcAddr");
        direct_icd_path = true;
    } else {
        CHECK(!std::strcmp(positional[0], "loader"));
        const HMODULE loader = LoadLibraryA(positional[1]);
        CHECK(loader);
        gipa = export_of<PFN_vkGetInstanceProcAddr>(loader, "vkGetInstanceProcAddr");
        if (positional.size() > 2) {
            const HMODULE icd = LoadLibraryA(positional[2]);
            CHECK(icd);
            driver.pfnGetInstanceProcAddr =
                export_of<PFN_vkGetInstanceProcAddrLUNARG>(icd, "vk_icdGetInstanceProcAddr");
            list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
            list.driverCount = 1;
            list.pDrivers = &driver;
            driver_list = &list;
        }
    }
#endif
    instance = create_instance();
    VkQueueFamilyProperties families[4];
    uint32_t family_count = 4;
    vkGetPhysicalDeviceQueueFamilyProperties(instance.physical, &family_count, families);
    CHECK(family_count >= 1);
    graphics_family = false;
    for (uint32_t i = 0; i < family_count && !graphics_family; ++i)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            graphics_family = true;
            compute_family = (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
            family = i;
        }
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(instance.physical, &properties);
    std::printf("device: %s, api %u.%u, graphics family: %s, path: %s\n", properties.deviceName,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), graphics_family ? "yes" : "no",
        direct_icd_path ? "ICD" : "loader");
    if (!graphics_family) {
        if (require_graphics) {
            std::puts("RESULT FAIL graphics required");
            return 3;
        }
        long before = checks;
        test_discovery();
        test_transfer_only();
        std::printf("PASS transfer-only gating: %ld checks\n", checks - before);
        vkDestroyInstance(instance.handle, nullptr);
        std::puts("RESULT PASS (transfer-only: extensions and commands absent)");
        return 0;
    }
    resource_layouts = properties.limits.maxUniformBufferRange != 0;
    std::printf("compute: %s; uniform and push-constant layouts: %s\n",
        compute_family ? "yes" : "no", resource_layouts ? "yes" : "no");
    if ((require_compute && !compute_family) || (require_resources && !resource_layouts)) {
        std::puts("RESULT FAIL required capability missing");
        return 3;
    }
    // The layout identifiers use push ranges that end at byte 32.
    if (resource_layouts) {
        std::printf("maxPushConstantsSize=%u\n", properties.limits.maxPushConstantsSize);
        if (properties.limits.maxPushConstantsSize < 32) {
            std::puts("RESULT FAIL maxPushConstantsSize below the push ranges used");
            return 3;
        }
    }
    if (!pipeline_limits_met(properties.limits)) return 3;
    if (compute_family) compute_words = read_words("compute.spv");
    vertex_words = read_words("vertex.spv");
    fragment_words = read_words("fragment.spv");
    fragment_quarter_words = quarter_scale(fragment_words);
    char compiler_full[MAX_PATH];
    const DWORD full_length = GetFullPathNameA(compiler_path, MAX_PATH, compiler_full, nullptr);
    CHECK(full_length && full_length < MAX_PATH);
    compiler = LoadLibraryExA(compiler_full, nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    CHECK(compiler);
    int ran = 0;
    for (const auto &group : groups) {
        if (only && std::strcmp(only, group.name)) continue;
        const long before = checks;
        std::printf("RUN %s\n", group.name);
        group.run();
        std::printf("PASS %s: %ld checks\n", group.name, checks - before);
        ++ran;
    }
    CHECK(ran > 0);
    vkDestroyInstance(instance.handle, nullptr);
    std::printf("RESULT PASS: %d groups, %ld checks\n", ran, checks);
    return 0;
}
