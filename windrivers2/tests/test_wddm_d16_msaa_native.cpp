// SPDX-License-Identifier: MIT
// Public Vulkan limits and image bindings, followed by a native WDDM
// depth draw and SAMPLE_ZERO resolve on the same adapter. No private Vulkan
// entry points are used. The backend draw has a 4x color auxiliary target.
#define VK_NO_PROTOTYPES
#define WIN32_NO_STATUS
#include "native_harness/harness.h"
#include <dxgi1_4.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <vector>

#include "osvgpu/compiler.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu_vulkan_wddm.hpp"

static int finish(const char *label, int status)
{
    probe_result(stdout, label, status == 0);
    return probe_finish(stdout, status);
}

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expr); \
        std::exit(finish("depth sample zero", 1)); \
    } \
} while (0)
#define OK(call) do { \
    const auto status = (call); \
    if (status != 0) { \
        std::printf("FAIL line %d: %s returned 0x%08x\n", __LINE__, #call, unsigned(status)); \
        std::exit(finish("depth sample zero", 1)); \
    } \
} while (0)

constexpr UINT side = 32;
constexpr UINT page = 4096;
static constexpr VkImageUsageFlags depth_usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

template<typename T>
static T function(FARPROC address)
{
    CHECK(address);
    T out;
    static_assert(sizeof(out) == sizeof(address));
    std::memcpy(&out, &address, sizeof(out));
    return out;
}

static void assert_vulkan_limits(HMODULE loader, HMODULE icd)
{
    const auto gipa = function<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        gipa(nullptr, "vkEnumerateInstanceExtensionProperties"));
    CHECK(enumerate);
    uint32_t ext_count = 0;
    OK(enumerate(nullptr, &ext_count, nullptr));
    std::vector<VkExtensionProperties> ext(ext_count);
    OK(enumerate(nullptr, &ext_count, ext.data()));
    const char *direct = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
    bool found = false;
    for (const auto &entry : ext) found |= !std::strcmp(entry.extensionName, direct);
    CHECK(found);
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr = function<PFN_vkGetInstanceProcAddrLUNARG>(
        GetProcAddress(icd, "vk_icdGetInstanceProcAddr"));
    VkDirectDriverLoadingListLUNARG drivers{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    drivers.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    drivers.driverCount = 1;
    drivers.pDrivers = &driver;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pNext = &drivers;
    create.pApplicationInfo = &app;
    create.enabledExtensionCount = 1;
    create.ppEnabledExtensionNames = &direct;
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    CHECK(create_instance);
    VkInstance instance = nullptr;
    OK(create_instance(&create, nullptr, &instance));
#define INSTANCE(name) const auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); CHECK(name)
    INSTANCE(vkEnumeratePhysicalDevices);
    INSTANCE(vkGetPhysicalDeviceProperties);
    INSTANCE(vkGetPhysicalDeviceFormatProperties);
    INSTANCE(vkGetPhysicalDeviceImageFormatProperties);
    INSTANCE(vkGetPhysicalDeviceMemoryProperties);
    INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
    INSTANCE(vkCreateDevice);
    INSTANCE(vkGetDeviceProcAddr);
    INSTANCE(vkDestroyInstance);
#undef INSTANCE
    uint32_t count = 1;
    VkPhysicalDevice physical = nullptr;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    const auto &limits = properties.limits;
    CHECK((limits.framebufferDepthSampleCounts & 5u) == 5u &&
        limits.maxFramebufferWidth >= side && limits.maxFramebufferHeight >= side &&
        limits.maxFramebufferLayers >= 1 && limits.maxImageDimension2D >= side &&
        limits.maxImageArrayLayers >= 1 && limits.maxMemoryAllocationCount >= 2);
    VkFormatProperties features{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_D16_UNORM, &features);
    CHECK(features.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    CHECK(features.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT);
    VkQueueFamilyProperties queue_props{};
    count = 1;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &queue_props);
    CHECK(count == 1 && queue_props.queueCount >= 1 && (queue_props.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    VkPhysicalDeviceMemoryProperties memory_props{};
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_props);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &queue;
    VkDevice device = nullptr;
    OK(vkCreateDevice(physical, &dc, nullptr, &device));
#define DEVICE(name) const auto name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); CHECK(name)
    DEVICE(vkCreateImage);
    DEVICE(vkGetImageMemoryRequirements);
    DEVICE(vkAllocateMemory);
    DEVICE(vkBindImageMemory);
    DEVICE(vkDestroyImage);
    DEVICE(vkFreeMemory);
    DEVICE(vkDestroyDevice);
#undef DEVICE
    VkDeviceSize sizes[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_D16_UNORM;
        info.extent = {side, side, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = i ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = depth_usage | (i ? 0 : VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        VkImageFormatProperties format{};
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, info.imageType,
            info.tiling, info.usage, 0, &format));
        CHECK((format.sampleCounts & info.samples) && format.maxExtent.width >= side &&
            format.maxExtent.height >= side && format.maxExtent.depth >= 1 &&
            format.maxMipLevels >= 1 && format.maxArrayLayers >= 1);
        if (!i) CHECK(!(format.sampleCounts & VK_SAMPLE_COUNT_4_BIT));
        std::printf("D16_LIMIT samples=0x%x extent=%ux%ux%u mips=%u layers=%u framebufferMask=0x%x\n",
            format.sampleCounts, format.maxExtent.width, format.maxExtent.height, format.maxExtent.depth,
            format.maxMipLevels, format.maxArrayLayers, limits.framebufferDepthSampleCounts);
        VkImage image = nullptr;
        OK(vkCreateImage(device, &info, nullptr, &image));
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image, &requirements);
        CHECK(requirements.alignment && requirements.size <= format.maxResourceSize &&
            requirements.size >= side * side * sizeof(uint16_t) * info.samples);
        sizes[i] = requirements.size;
        uint32_t type = 0;
        while (type < memory_props.memoryTypeCount && !(requirements.memoryTypeBits & (1u << type)))
            ++type;
        CHECK(type < memory_props.memoryTypeCount);
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mi.allocationSize = requirements.size + requirements.alignment;
        mi.memoryTypeIndex = type;
        CHECK(mi.allocationSize <= memory_props.memoryHeaps[memory_props.memoryTypes[type].heapIndex].size);
        VkDeviceMemory memory = nullptr;
        OK(vkAllocateMemory(device, &mi, nullptr, &memory));
        OK(vkBindImageMemory(device, image, memory, requirements.alignment));
        vkDestroyImage(device, image, nullptr);
        vkFreeMemory(device, memory, nullptr);
    }
    CHECK(sizes[1] > sizes[0]);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
}

static const osvgpu_wddm_calls calls{D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo,
    D3DKMTCreateDevice, D3DKMTCreateContext, osvgpu_kmt_create_allocation,
    osvgpu_kmt_destroy_allocation, D3DKMTDestroyContext, osvgpu_kmt_destroy_device,
    D3DKMTCloseAdapter, D3DKMTRender, D3DKMTSignalSynchronizationObjectFromGpu2, D3DKMTLock, D3DKMTUnlock};

static LUID adapter_luid()
{
    IDXGIFactory1 *factory = nullptr;
    OK(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory)));
    IDXGIAdapter1 *adapter = nullptr;
    LUID luid{};
    unsigned matches = 0;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        OK(adapter->GetDesc1(&desc));
        adapter->Release();
        if (osvgpu_wddm_candidate(desc, desc.AdapterLuid)) {
            luid = desc.AdapterLuid;
            ++matches;
        }
    }
    factory->Release();
    CHECK(matches == 1);
    return luid;
}

static UINT aligned(UINT bytes) { return (bytes + page - 1) & ~(page - 1); }

struct Allocation {
    void *bytes = nullptr;
    D3DKMT_HANDLE handle = 0;
    bool owned = false;

    void reserve(UINT size)
    {
        bytes = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        CHECK(bytes);
    }

    void release(D3DKMT_HANDLE device)
    {
        OK(osvgpu_destroy_wddm_buffer(device, handle, calls));
        CHECK(VirtualFree(bytes, 0, MEM_RELEASE));
    }
};

static std::vector<uint32_t> shader(const char *name)
{
    auto *file = std::fopen(name, "rb");
    CHECK(file);
    std::vector<uint32_t> words(4096);
    const size_t count = std::fread(words.data(), sizeof(uint32_t), words.size(), file);
    CHECK(count && std::feof(file) && !std::ferror(file));
    std::fclose(file);
    words.resize(count);
    return words;
}

static uint32_t bits(float value)
{
    uint32_t result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

static void backend(HMODULE compiler, bool stencil)
{
    const auto compile = function<decltype(&osvgpu_compiler_compile_spirv_graphics)>(
        GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_graphics"));
    const auto release = function<decltype(&osvgpu_compiler_free)>(GetProcAddress(compiler, "osvgpu_compiler_free"));
    osvgpu_wddm_probe_state state{};
    D3DKMT_CREATECONTEXT context{};
    OK(osvgpu_open_wddm_transfer_queue(adapter_luid(), state, context, calls));
    CHECK(state.d16_msaa4);
    CHECK(!stencil || state.d24s8);
    const uint32_t depth_format = stencil ? OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT :
        OSVGPU_DXGI_FORMAT_D16_UNORM;
    const UINT sample_bytes = stencil ? 4 : 2;
    Allocation depth, target, color, vs, fs, vertex, staging;
    for (auto *allocation : {&depth, &target}) {
        const bool msaa = allocation == &depth;
        osvgpu_mip_level level{};
        OK(osvgpu_depth_sample_layout_make(depth_format, side, side,
            msaa ? 2u : 1u, &level));
        osvgpu_umd_resource_desc desc{};
        desc.width = desc.height = side;
        desc.pitch = level.row_bytes;
        desc.allocation_bytes = aligned(level.bytes);
        desc.format = depth_format;
        desc.flags = msaa ? OSVGPU_UMD_RESOURCE_DEPTH_4X : OSVGPU_UMD_RESOURCE_DEPTH;
        allocation->reserve(desc.allocation_bytes);
        OK(osvgpu_create_wddm_linear_allocation(state.device, allocation->bytes, desc,
            allocation->handle, allocation->owned, calls));
    }
    osvgpu_mip_layout layout{};
    OK(osvgpu_rgba8_4x_layout_make(side, side, &layout));
    osvgpu_umd_resource_desc rgba{};
    rgba.width = rgba.height = side;
    rgba.pitch = layout.levels[0].row_bytes;
    rgba.allocation_bytes = aligned(layout.bytes);
    rgba.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    rgba.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
    color.reserve(rgba.allocation_bytes);
    OK(osvgpu_create_wddm_linear_allocation(state.device, color.bytes, rgba,
        color.handle, color.owned, calls));

    const auto v = shader("vertex.spv");
    const auto f = shader("fragment.spv");
    const osvgpu_spirv_request vr{sizeof(vr), OSVGPU_SPIRV_ABI, OSVGPU_SPIRV_VERTEX, 89,
        uint32_t(v.size()), 12, v.data(), "copyPosition"};
    const osvgpu_spirv_request fr{sizeof(fr), OSVGPU_SPIRV_ABI, OSVGPU_SPIRV_FRAGMENT, 89,
        uint32_t(f.size()), 5, f.data(), "shade"};
    osvgpu_spirv_graphics pipeline{};
    pipeline.vertex.size = pipeline.fragment.size = sizeof(pipeline.vertex);
    pipeline.vertex.abi = pipeline.fragment.abi = OSVGPU_COMPILER_ABI;
    char error[256]{};
    const auto compiled = compile(&vr, &fr, &pipeline, error, sizeof(error));
    if (compiled) std::printf("compiler: %s\n", error);
    OK(compiled);

    for (auto *allocation : {&vs, &fs}) {
        const auto &program = allocation == &vs ? pipeline.vertex : pipeline.fragment;
        const UINT bytes = aligned(OSVGPU_SHADER_HEADER_BYTES + program.code_bytes);
        allocation->reserve(bytes);
        size_t written = 0;
        OK(osvgpu_shader_image_pack(program.sph, program.code, program.code_bytes,
            allocation->bytes, bytes, &written));
        OK(osvgpu_create_wddm_shader_image(state.device, allocation->bytes, bytes, program.code_bytes,
            allocation->handle, allocation->owned, calls));
    }
    const float vertices[2][3][4] = {
        {{-1, -1, 0, 1}, {1, -1, 0, 1}, {-1, 1, 0, 1}},
        {{-1, -1, 0, 1}, {-1, 1, 0, 1}, {1, 1, 0, 1}},
    };
    vertex.reserve(page);
    OK(osvgpu_create_wddm_buffer(state.device, vertex.bytes, page, vertex.handle,
        vertex.owned, calls, nullptr, sizeof(vertices)));
    const UINT scratch_bytes = 4 * sample_bytes * side * side;
    staging.reserve(scratch_bytes);
    OK(osvgpu_create_wddm_buffer(state.device, staging.bytes, scratch_bytes, staging.handle,
        staging.owned, calls));

    osvgpu_wddm_spirv_depth_draw draw{};
    draw.instances = 1;
    draw.compare = 8;
    draw.depth_write = 1;
    draw.draw.vertex_bytes = pipeline.vertex.code_bytes;
    draw.draw.fragment_bytes = pipeline.fragment.code_bytes;
    draw.draw.vertex_gprs = pipeline.vertex.gprs;
    draw.draw.fragment_gprs = pipeline.fragment.gprs;
    draw.draw.vertex_inputs = pipeline.vertex_inputs;
    draw.draw.vertex_outputs = pipeline.vertex_outputs;
    draw.draw.fragment_inputs = pipeline.fragment_inputs;
    release(&pipeline.vertex);
    release(&pipeline.fragment);
    draw.draw.state.stride = sizeof(vertices[0][0]);
    draw.draw.state.vertex_count = 3;
    draw.draw.state.scale[0] = draw.draw.state.scale[1] = bits(float(side) / 2);
    draw.draw.state.scale[2] = bits(1.0f);
    draw.draw.state.offset[0] = draw.draw.state.offset[1] = bits(float(side) / 2);
    draw.draw.state.scissor[2] = draw.draw.state.scissor[3] = side;
    constexpr unsigned standard_samples[][2] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
    unsigned mismatches = 0, distinguishes[4]{};
    for (unsigned test = 0; test < 2; ++test) {
        std::memcpy(vertex.bytes, vertices[test], sizeof(vertices[test]));
        MemoryBarrier();
        if (stencil) {
            const int32_t bounds[] = {0, 0, side, side};
            OK(osvgpu_submit_wddm_depth_stencil_clear(state, calls, depth.handle,
                bits(1.0f), 0x3c, OSVGPU_CLEAR_DEPTH_ASPECT | OSVGPU_CLEAR_STENCIL_ASPECT, bounds));
            const osvgpu_spirv_stencil_face face{1, 1, 3, 8, 255, 255, 0x95};
            const osvgpu_wddm_spirv_depth_stencil_draw stencil_draw{draw, 1, 1, face, face};
            OK(osvgpu_submit_wddm_depth_stencil_draw(state, calls, stencil_draw, color.handle,
                vs.handle, fs.handle, vertex.handle, depth.handle, 0));
        } else {
            OK(osvgpu_submit_wddm_depth_clear(state, calls, depth.handle, bits(1.0f)));
            OK(osvgpu_submit_wddm_depth_draw(state, calls, draw, color.handle, vs.handle,
                fs.handle, vertex.handle, depth.handle, 0));
        }
        OK(osvgpu_submit_wddm_d16_sample_zero(state, calls, depth.handle, target.handle,
            staging.handle, staging.bytes, scratch_bytes, 0, 0, side, side, stencil));

        // Round-trip the single-sample destination, not the resolve scratch.
        std::memset(staging.bytes, 0x5a, scratch_bytes);
        MemoryBarrier();
        const osvgpu_wddm_d16_upload readback{0, 0, 0, 0, 0, side * sample_bytes, 0, 0, side, side};
        OK(osvgpu_submit_wddm_d16_transfer(state, calls, readback, target.handle, staging.handle,
            true, false, stencil));
        MemoryBarrier();
        const auto *values = static_cast<const uint8_t *>(staging.bytes);
        for (unsigned y = 0; y < side; ++y) {
            for (unsigned x = 0; x < side; ++x) {
                bool covered[4]{};
                for (unsigned i = 0; i < 4; ++i) {
                    const auto sx = 16 * x + standard_samples[i][0];
                    const auto sy = 16 * y + standard_samples[i][1];
                    covered[i] = test ? sx < sy : sx + sy < 16 * side;
                    distinguishes[i] += covered[0] != covered[i];
                }
                const uint32_t expected = stencil ? (covered[0] ? 0x95000000u : 0x3cffffffu)
                    : (covered[0] ? 0u : UINT16_MAX);
                uint32_t actual = 0;
                std::memcpy(&actual, values + (y * side + x) * sample_bytes, sample_bytes);
                if (actual != expected && mismatches++ < 8)
                    std::printf("pattern %u pixel %u,%u expected=%#x got=%#x\n",
                        test, x, y, expected, actual);
            }
        }
        for (UINT i = side * side * sample_bytes; i < scratch_bytes; ++i)
            CHECK(values[i] == 0x5a);
    }
    std::printf("%s_SAMPLE_ZERO texels=%u different_from_samples_1_2_3=%u,%u,%u mismatches=%u\n",
        stencil ? "D24S8" : "D16", 2 * side * side, distinguishes[1], distinguishes[2], distinguishes[3], mismatches);
    CHECK(distinguishes[1] && distinguishes[2] && distinguishes[3] && !mismatches);

    for (auto *allocation : {&staging, &vertex, &fs, &vs, &color, &target, &depth})
        allocation->release(state.device);
    OK(osvgpu_cleanup_wddm_probe(state, calls));
}

struct depth_args {
    const char *paths[3]{};
    unsigned count = 0;
    bool stencil = false;
};

static int parse_mode(int, char *const argv[], void *data)
{
    auto &args = *static_cast<depth_args *>(data);
    if (args.count < 3 && argv[0][0] && argv[0][0] != '-') {
        args.paths[args.count++] = argv[0];
        return 1;
    }
    if (args.count == 3 && !args.stencil && !std::strcmp(argv[0], "d24s8")) {
        args.stencil = true;
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    probe_options options{};
    depth_args mode;
    if (!probe_parse(argc, argv, parse_mode, &mode, &options) ||
        options.adapter != PROBE_OURS || mode.count != 3)
        return finish("arguments", 2);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const auto loader = LoadLibraryA(mode.paths[0]);
    const auto icd = LoadLibraryA(mode.paths[1]);
    const auto compiler = LoadLibraryExA(mode.paths[2], nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!loader || !icd || !compiler)
        return finish("library setup", 2);
    std::printf("ICD: %s (direct driver loading)\n", mode.paths[1]);
    assert_vulkan_limits(loader, icd);
    backend(compiler, mode.stencil);
    std::puts("RESULT PASS");
    return finish("depth sample zero", 0);
}
