// SPDX-License-Identifier: MIT
// Native checks of 4x RGBA8 colour rendering and resolve through the Vulkan
// loader and the installed ICD, on a miniport with OSVGPU_INTERNAL_RGBA8_MSAA4.
//
//   test_vulkan_msaa_resolve_native.exe <vulkan-1.dll> [--only=<group>] [--icd=<icd.dll>]
//
// Without --icd the loader selects the installed ICD. --icd loads one DLL
// through VK_LUNARG_direct_driver_loading (exclusive) instead; it is for
// controls with a deliberately broken driver.
//
// vertex.spv and uniform.spv (tests/spirv/vertex.spvasm and uniform.spvasm)
// must be in the working directory. Each triangle takes its colour from a
// uniform buffer. Every limit and format feature these calls depend on is
// queried and asserted first (need_limits and create_image).
//
// The expected pixels come from a model in this file: four colours per pixel at
// the standard 4x sample positions, a triangle colours the samples inside it,
// and a resolve is the average of the four. Every colour channel used is a
// multiple of 4, so each average is exact and no rounding rule is involved.
// No triangle edge comes closer than 1/64 pixel to any sample (checked).
//
// Groups:
//   limits    what the driver reports for 4x colour, and that every image the
//             other groups create is inside the reported limits.
//   resolve   vkCmdResolveImage of the whole image, at three extents.
//   resolve2  vkCmdResolveImage2KHR: two regions with different source and
//             destination offsets into a larger image; every other byte stays.
//             Also the 1.0 command with the same regions.
//   load      samples are kept across render passes (storeOp STORE, loadOp LOAD).
//   clear     vkCmdClearAttachments of a rectangle of a 4x attachment.
//   subpass   a subpass resolve attachment, read through vkCmdCopyImageToBuffer.
#define VK_NO_PROTOTYPES
#include "vulkan_native_probe.hpp"
#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

static unsigned checks, failures, group_failures;

#define NEED(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::printf("RESULT FAIL\n"); \
        std::exit(vulkan_probe::finish("vulkan checks", 1)); \
    } \
} while (0)
#define OK(call) NEED((call) == VK_SUCCESS)
#define EXPECT(expression) do { \
    ++checks; \
    if (!(expression)) { \
        ++failures; \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
    } \
} while (0)

#define GLOBAL_FUNCTIONS(X) \
    X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties)
#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) \
    X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) X(vkGetImageSubresourceLayout) X(vkCreateImageView) \
    X(vkDestroyImageView) X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) \
    X(vkWaitForFences) X(vkQueueSubmit) X(vkCmdPipelineBarrier) X(vkCmdBeginRenderPass) \
    X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers) \
    X(vkCmdBindDescriptorSets) X(vkCmdDraw) X(vkCmdClearAttachments) X(vkCmdResolveImage) \
    X(vkCmdCopyImageToBuffer)

static PFN_vkGetInstanceProcAddr get_instance_proc;
static PFN_vkGetInstanceProcAddr direct_icd; // --icd
#define DECLARE(name) static PFN_##name name;
GLOBAL_FUNCTIONS(DECLARE)
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
static PFN_vkCmdResolveImage2KHR resolve2;

static const uint64_t SECONDS_30 = 30000000000ull;
static const VkFormat FORMAT = VK_FORMAT_R8G8B8A8_UNORM;
static const VkImageUsageFlags ATTACHMENT_USAGE =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
static const VkImageUsageFlags DESTINATION_USAGE =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

// Every channel is a multiple of 4.
struct Color { uint8_t c[4]; };
static const Color CLEARED{{0, 64, 128, 252}}, FIRST{{252, 0, 64, 128}},
    SECOND{{64, 252, 0, 64}}, PATCH{{128, 128, 252, 0}};
static const uint8_t GUARD = 0x5a;

// ----------------------------------------------------------------- model --
// Standard 4x sample positions, in sixteenths of a pixel.
static const int SAMPLE[4][2] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};

struct Triangle { int v[3][2]; Color color; }; // vertices in sixteenths

struct Model {
    uint32_t width, height;
    std::vector<Color> samples; // 4 per pixel
    Model(uint32_t w, uint32_t h) : width(w), height(h), samples(size_t(w) * h * 4) {}
    void clear(const Color &color, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h)
    {
        for (uint32_t y = y0; y < y0 + h; ++y)
            for (uint32_t x = x0; x < x0 + w; ++x)
                for (unsigned s = 0; s < 4; ++s) samples[(size_t(y) * width + x) * 4 + s] = color;
    }
    void clear(const Color &color) { clear(color, 0, 0, width, height); }
    void draw(const Triangle &t)
    {
        double length[3];
        for (unsigned e = 0; e < 3; ++e) {
            const double dx = t.v[(e + 1) % 3][0] - t.v[e][0], dy = t.v[(e + 1) % 3][1] - t.v[e][1];
            length[e] = std::sqrt(dx * dx + dy * dy);
            NEED(length[e] > 0);
        }
        for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x)
            for (unsigned s = 0; s < 4; ++s) {
                const long long px = 16ll * x + SAMPLE[s][0], py = 16ll * y + SAMPLE[s][1];
                unsigned positive = 0, negative = 0;
                for (unsigned e = 0; e < 3; ++e) {
                    const int *a = t.v[e], *b = t.v[(e + 1) % 3];
                    const long long side = (long long)(b[0] - a[0]) * (py - a[1]) -
                        (long long)(b[1] - a[1]) * (px - a[0]);
                    // 1/64 pixel is a quarter of a sixteenth.
                    NEED(std::fabs(double(side)) / length[e] >= 0.25);
                    if (side > 0) ++positive; else ++negative;
                }
                if (positive == 3 || negative == 3)
                    samples[(size_t(y) * width + x) * 4 + s] = t.color;
            }
    }
    Color resolved(uint32_t x, uint32_t y) const
    {
        Color out{};
        for (unsigned c = 0; c < 4; ++c) {
            unsigned sum = 0;
            for (unsigned s = 0; s < 4; ++s) sum += samples[(size_t(y) * width + x) * 4 + s].c[c];
            NEED(!(sum % 4));
            out.c[c] = uint8_t(sum / 4);
        }
        return out;
    }
    // Pixels whose samples are not all alike: only multisampling shows them.
    unsigned mixed() const
    {
        unsigned count = 0;
        for (size_t p = 0; p < samples.size(); p += 4)
            for (unsigned s = 1; s < 4; ++s)
                if (std::memcmp(samples[p].c, samples[p + s].c, 4)) { ++count; break; }
        return count;
    }
};

// A right isosceles triangle at the top left and a 2:1 triangle at the bottom
// right. Vertices on odd sixteenths keep every edge away from every sample.
static Triangle first_triangle(uint32_t width, uint32_t height)
{
    const int leg = 16 * (int(std::min(width, height)) - 5);
    const int x = 33, y = 17;
    return {{{x, y}, {x + leg, y}, {x, y + leg}}, FIRST};
}

static Triangle second_triangle(uint32_t width, uint32_t height)
{
    const int rise = 16 * int(std::min((width - 4) / 2, height - 3));
    const int x = 16 * (int(width) - 2) + 1, y = 16 * (int(height) - 1) - 1;
    return {{{x, y}, {x - 2 * rise, y}, {x, y - rise}}, SECOND};
}

// --------------------------------------------------------------- objects --
template <class T> static void load(T &out, PFN_vkVoidFunction in)
{
    std::memcpy(&out, &in, sizeof(out));
}

struct Env {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    // The uniform buffer's two slots and the set that shows each: the colour of
    // triangle 0 and of triangle 1.
    VkDescriptorSet colors[2] = {};
    VkBuffer color_buffer = VK_NULL_HANDLE;
    VkDeviceMemory color_memory = VK_NULL_HANDLE;
};

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr;
    VkDeviceSize bytes = 0;
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    uint8_t *data = nullptr; // linear images only
    VkSubresourceLayout linear{};
};

static VkDeviceMemory allocate(Env &env, const VkMemoryRequirements &requirements)
{
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(env.physical, &memory);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    while (info.memoryTypeIndex < memory.memoryTypeCount &&
        (!(requirements.memoryTypeBits & (1u << info.memoryTypeIndex)) ||
         (memory.memoryTypes[info.memoryTypeIndex].propertyFlags & wanted) != wanted))
        ++info.memoryTypeIndex;
    NEED(info.memoryTypeIndex < memory.memoryTypeCount);
    const uint32_t heap = memory.memoryTypes[info.memoryTypeIndex].heapIndex;
    NEED(heap < memory.memoryHeapCount && requirements.size <= memory.memoryHeaps[heap].size);
    info.allocationSize = requirements.size;
    VkDeviceMemory out = VK_NULL_HANDLE;
    OK(vkAllocateMemory(env.device, &info, nullptr, &out));
    return out;
}

static Buffer create_buffer(Env &env, VkBufferUsageFlags usage, VkDeviceSize bytes)
{
    Buffer out;
    out.bytes = bytes;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = usage;
    OK(vkCreateBuffer(env.device, &info, nullptr, &out.buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(env.device, out.buffer, &requirements);
    out.memory = allocate(env, requirements);
    OK(vkBindBufferMemory(env.device, out.buffer, out.memory, 0));
    void *mapped = nullptr;
    OK(vkMapMemory(env.device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.data = static_cast<uint8_t *>(mapped);
    return out;
}

static void destroy_buffer(Env &env, Buffer &buffer)
{
    vkDestroyBuffer(env.device, buffer.buffer, nullptr);
    vkFreeMemory(env.device, buffer.memory, nullptr);
    buffer = {};
}

// Every image is first looked up in the reported limits.
static void need_supported(Env &env, VkImageTiling tiling, VkImageUsageFlags usage,
    VkSampleCountFlagBits samples, uint32_t width, uint32_t height)
{
    VkImageFormatProperties limits{};
    OK(vkGetPhysicalDeviceImageFormatProperties(env.physical, FORMAT, VK_IMAGE_TYPE_2D, tiling,
        usage, 0, &limits));
    NEED((limits.sampleCounts & samples) && width <= limits.maxExtent.width &&
        height <= limits.maxExtent.height && limits.maxMipLevels >= 1 && limits.maxArrayLayers >= 1);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    NEED(width <= properties.limits.maxImageDimension2D &&
        height <= properties.limits.maxImageDimension2D);
    if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
        NEED((properties.limits.framebufferColorSampleCounts & samples) &&
            width <= properties.limits.maxFramebufferWidth &&
            height <= properties.limits.maxFramebufferHeight &&
            properties.limits.maxFramebufferLayers >= 1);
}

// An optimal attachment (1x or 4x), or a linear resolve destination filled with
// the guard byte.
static Image create_image(Env &env, uint32_t width, uint32_t height, VkSampleCountFlagBits samples,
    bool linear)
{
    Image out;
    out.width = width;
    out.height = height;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = FORMAT;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = samples;
    info.tiling = linear ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
    info.usage = linear ? DESTINATION_USAGE : ATTACHMENT_USAGE;
    info.initialLayout = linear ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_UNDEFINED;
    need_supported(env, info.tiling, info.usage, samples, width, height);
    OK(vkCreateImage(env.device, &info, nullptr, &out.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(env.device, out.image, &requirements);
    out.memory = allocate(env, requirements);
    OK(vkBindImageMemory(env.device, out.image, out.memory, 0));
    if (linear) {
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        vkGetImageSubresourceLayout(env.device, out.image, &subresource, &out.linear);
        NEED(out.linear.rowPitch >= width * 4ull);
        void *mapped = nullptr;
        OK(vkMapMemory(env.device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
        out.data = static_cast<uint8_t *>(mapped) + out.linear.offset;
        std::memset(mapped, GUARD, static_cast<size_t>(requirements.size));
    } else {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = out.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = FORMAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        OK(vkCreateImageView(env.device, &view, nullptr, &out.view));
    }
    return out;
}

static void destroy_image(Env &env, Image &image)
{
    if (image.view) vkDestroyImageView(env.device, image.view, nullptr);
    vkDestroyImage(env.device, image.image, nullptr);
    vkFreeMemory(env.device, image.memory, nullptr);
    image = {};
}

// One subpass with a 4x colour attachment and, optionally, a resolve
// attachment. The external dependencies cover the transfer that follows and, on
// a loading pass, the transfer or colour write before it.
static VkRenderPass create_pass(Env &env, bool load_samples, bool with_resolve)
{
    VkAttachmentDescription attachments[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        attachments[i].format = FORMAT;
        attachments[i].samples = i ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT;
        attachments[i].loadOp = i ? VK_ATTACHMENT_LOAD_OP_DONT_CARE :
            load_samples ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachments[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[i].initialLayout = !i && load_samples ?
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[i].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference resolve{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    subpass.pResolveAttachments = with_resolve ? &resolve : nullptr;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT |
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = with_resolve ? 2 : 1;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass out = VK_NULL_HANDLE;
    OK(vkCreateRenderPass(env.device, &info, nullptr, &out));
    return out;
}

static VkFramebuffer create_framebuffer(Env &env, VkRenderPass pass, const Image &color,
    const Image *resolve)
{
    const VkImageView views[2] = {color.view, resolve ? resolve->view : VK_NULL_HANDLE};
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = pass;
    info.attachmentCount = resolve ? 2 : 1;
    info.pAttachments = views;
    info.width = color.width;
    info.height = color.height;
    info.layers = 1;
    VkFramebuffer out = VK_NULL_HANDLE;
    OK(vkCreateFramebuffer(env.device, &info, nullptr, &out));
    return out;
}

static void need_limits(Env &env, uint32_t width, uint32_t height)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    const VkPhysicalDeviceLimits &limits = properties.limits;
    NEED(limits.maxVertexInputAttributes >= 1 && limits.maxVertexInputBindings >= 1 &&
        limits.maxVertexInputBindingStride >= 16);
    // Position and one vec4 location leave the vertex stage.
    NEED(limits.maxVertexOutputComponents >= 8);
    NEED(limits.maxViewports >= 1 && width <= limits.maxViewportDimensions[0] &&
        height <= limits.maxViewportDimensions[1] && limits.viewportBoundsRange[0] <= 0 &&
        float(std::max(width, height)) <= limits.viewportBoundsRange[1]);
    NEED(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1);
    // resolve2 holds up to six allocations at once.
    NEED(limits.maxMemoryAllocationCount >= 6);
    // One fragment uniform buffer and one colour attachment.
    NEED(limits.maxBoundDescriptorSets >= 1 && limits.maxPerStageDescriptorUniformBuffers >= 1 &&
        limits.maxDescriptorSetUniformBuffers >= 1 && limits.maxPerStageResources >= 2 &&
        limits.maxUniformBufferRange >= 16 && limits.minUniformBufferOffsetAlignment >= 1);
    VkFormatProperties position{};
    vkGetPhysicalDeviceFormatProperties(env.physical, VK_FORMAT_R32G32B32A32_SFLOAT, &position);
    NEED(position.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
}

static VkPipeline create_pipeline(Env &env, VkRenderPass pass, uint32_t width, uint32_t height)
{
    need_limits(env, width, height);
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto &stage : stages)
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = env.vertex;
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = env.fragment;
    stages[1].pName = "shade";
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkViewport viewport{0, 0, float(width), float(height), 0, 1};
    const VkRect2D scissor{{0, 0}, {width, height}};
    VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    views.viewportCount = views.scissorCount = 1;
    views.pViewports = &viewport;
    views.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_4_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &views;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.layout = env.layout;
    info.renderPass = pass;
    info.basePipelineIndex = -1;
    VkPipeline out = VK_NULL_HANDLE;
    OK(vkCreateGraphicsPipelines(env.device, VK_NULL_HANDLE, 1, &info, nullptr, &out));
    return out;
}

// The 4x target of one extent with the objects that draw into it.
struct Scene {
    Image color, single; // single is the subpass resolve attachment, if any
    VkRenderPass pass = VK_NULL_HANDLE, loading = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE, loading_framebuffer = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    Buffer vertices;
};

static Scene create_scene(Env &env, uint32_t width, uint32_t height, bool with_resolve = false)
{
    Scene scene;
    scene.color = create_image(env, width, height, VK_SAMPLE_COUNT_4_BIT, false);
    if (with_resolve)
        scene.single = create_image(env, width, height, VK_SAMPLE_COUNT_1_BIT, false);
    const Image *resolve = with_resolve ? &scene.single : nullptr;
    scene.pass = create_pass(env, false, with_resolve);
    scene.framebuffer = create_framebuffer(env, scene.pass, scene.color, resolve);
    if (!with_resolve) {
        scene.loading = create_pass(env, true, false);
        scene.loading_framebuffer = create_framebuffer(env, scene.loading, scene.color, nullptr);
    }
    scene.pipeline = create_pipeline(env, scene.pass, width, height);
    // Triangle 0 and triangle 1 of every scene.
    scene.vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 96);
    const Triangle triangles[2] = {first_triangle(width, height),
        second_triangle(width, height)};
    float data[6][4];
    for (unsigned i = 0; i < 6; ++i) {
        const int *v = triangles[i / 3].v[i % 3];
        data[i][0] = float(v[0] / 8.0 / width - 1.0);
        data[i][1] = float(v[1] / 8.0 / height - 1.0);
        data[i][2] = 0;
        data[i][3] = 1;
    }
    std::memcpy(scene.vertices.data, data, sizeof(data));
    return scene;
}

static void destroy_scene(Env &env, Scene &scene)
{
    vkDestroyPipeline(env.device, scene.pipeline, nullptr);
    vkDestroyFramebuffer(env.device, scene.framebuffer, nullptr);
    vkDestroyRenderPass(env.device, scene.pass, nullptr);
    if (scene.loading) {
        vkDestroyFramebuffer(env.device, scene.loading_framebuffer, nullptr);
        vkDestroyRenderPass(env.device, scene.loading, nullptr);
    }
    destroy_buffer(env, scene.vertices);
    destroy_image(env, scene.color);
    if (scene.single.image) destroy_image(env, scene.single);
}

// ------------------------------------------------------------- commands --
static VkCommandBuffer allocate_commands(Env &env, VkCommandBufferLevel level)
{
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = env.pool;
    info.level = level;
    info.commandBufferCount = 1;
    VkCommandBuffer out = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(env.device, &info, &out));
    return out;
}

// Records, submits and waits for the fence.
static void run(Env &env, const std::function<void(VkCommandBuffer)> &body)
{
    const VkCommandBuffer command = allocate_commands(env, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    OK(vkBeginCommandBuffer(command, &begin));
    body(command);
    OK(vkEndCommandBuffer(command));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    OK(vkQueueSubmit(env.queue, 1, &submit, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    OK(vkResetFences(env.device, 1, &env.fence));
}

static void begin_pass(VkCommandBuffer command, const Scene &scene, bool loading,
    VkSubpassContents contents = VK_SUBPASS_CONTENTS_INLINE)
{
    VkClearValue clear[2]{};
    for (unsigned c = 0; c < 4; ++c) clear[0].color.float32[c] = CLEARED.c[c] / 255.0f;
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = loading ? scene.loading : scene.pass;
    info.framebuffer = loading ? scene.loading_framebuffer : scene.framebuffer;
    info.renderArea = {{0, 0}, {scene.color.width, scene.color.height}};
    info.clearValueCount = scene.single.image ? 2 : 1;
    info.pClearValues = clear;
    vkCmdBeginRenderPass(command, &info, contents);
}

// Triangle 0 is drawn in FIRST and triangle 1 in SECOND, as in the model.
static void draw_triangle(Env &env, VkCommandBuffer command, const Scene &scene, unsigned which)
{
    const VkDeviceSize offset = 0;
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, scene.pipeline);
    vkCmdBindVertexBuffers(command, 0, 1, &scene.vertices.buffer, &offset);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, env.layout, 0, 1,
        &env.colors[which], 0, nullptr);
    vkCmdDraw(command, 3, 1, which * 3, 0);
}

static void destination_barrier(VkCommandBuffer command, const Image &image, bool before)
{
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = before ? VK_ACCESS_HOST_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = before ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_HOST_READ_BIT;
    barrier.oldLayout = before ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_GENERAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command, before ? VK_PIPELINE_STAGE_HOST_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
        before ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 0,
        nullptr, 1, &barrier);
}

struct Region { uint32_t sx, sy, dx, dy, width, height; };

static void resolve(VkCommandBuffer command, const Image &source, const Image &destination,
    const std::vector<Region> &regions, bool second_form)
{
    destination_barrier(command, destination, true);
    const VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    std::vector<VkImageResolve> first;
    std::vector<VkImageResolve2KHR> second;
    for (const Region &r : regions) {
        const VkOffset3D from{int32_t(r.sx), int32_t(r.sy), 0}, to{int32_t(r.dx), int32_t(r.dy), 0};
        const VkExtent3D extent{r.width, r.height, 1};
        first.push_back({layers, from, layers, to, extent});
        second.push_back({VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2_KHR, nullptr, layers, from, layers, to,
            extent});
    }
    if (second_form) {
        VkResolveImageInfo2KHR info{VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2_KHR};
        info.srcImage = source.image;
        info.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        info.dstImage = destination.image;
        info.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        info.regionCount = static_cast<uint32_t>(second.size());
        info.pRegions = second.data();
        resolve2(command, &info);
    } else {
        vkCmdResolveImage(command, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            destination.image, VK_IMAGE_LAYOUT_GENERAL, static_cast<uint32_t>(first.size()),
            first.data());
    }
    destination_barrier(command, destination, false);
}

static std::vector<Region> whole(const Image &image)
{
    return {{0, 0, 0, 0, image.width, image.height}};
}

// Compares rows of "pitch" bytes: pixels inside a region hold the model's
// resolve of the source pixel, and every other byte is still the guard.
static void compare(const char *what, const Model &model, const uint8_t *data, uint64_t pitch,
    uint32_t width, uint32_t height, const std::vector<Region> &regions)
{
    NEED(pitch >= width * 4ull && !(pitch % 4));
    uint64_t wrong = 0, inside = 0, disturbed = 0, partial = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *row = data + y * pitch;
        for (uint64_t x = 0; x < pitch / 4; ++x) {
            const Region *hit = nullptr;
            for (const Region &r : regions)
                if (x >= r.dx && x < uint64_t(r.dx) + r.width && y >= r.dy && y < r.dy + r.height)
                    hit = &r;
            if (!hit) {
                for (unsigned c = 0; c < 4; ++c) disturbed += row[x * 4 + c] != GUARD;
                continue;
            }
            const Color want = model.resolved(uint32_t(x) - hit->dx + hit->sx, y - hit->dy + hit->sy);
            ++inside;
            bool pure = false;
            for (const Color *known : {&CLEARED, &FIRST, &SECOND, &PATCH})
                pure |= !std::memcmp(want.c, known->c, 4);
            partial += !pure;
            if (std::memcmp(row + x * 4, want.c, 4) && !wrong++)
                std::printf("  %s first wrong pixel (%u,%u): got %u,%u,%u,%u want %u,%u,%u,%u\n",
                    what, unsigned(x), y, row[x * 4], row[x * 4 + 1], row[x * 4 + 2],
                    row[x * 4 + 3], want.c[0], want.c[1], want.c[2], want.c[3]);
        }
    }
    uint64_t expected = 0;
    for (const Region &r : regions) expected += uint64_t(r.width) * r.height;
    std::printf("  %s: %llu resolved pixels (%llu blended), %llu wrong, %llu guard bytes changed\n",
        what, (unsigned long long)inside, (unsigned long long)partial, (unsigned long long)wrong,
        (unsigned long long)disturbed);
    EXPECT(inside == expected);
    EXPECT(!wrong);
    EXPECT(!disturbed);
    EXPECT(partial > 0); // a 1x rendering would only show the pure colours
}

static void compare(const char *what, const Model &model, const Image &destination,
    const std::vector<Region> &regions)
{
    compare(what, model, destination.data, destination.linear.rowPitch, destination.width,
        destination.height, regions);
}

// ---------------------------------------------------------------- groups --
static void run_limits(Env &env)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    const VkPhysicalDeviceLimits &limits = properties.limits;
    std::printf("  framebufferColorSampleCounts=0x%x framebufferDepthSampleCounts=0x%x "
        "sampledImageColorSampleCounts=0x%x standardSampleLocations=%u maxImageDimension2D=%u "
        "maxFramebuffer=%ux%u\n", limits.framebufferColorSampleCounts,
        limits.framebufferDepthSampleCounts, limits.sampledImageColorSampleCounts,
        limits.standardSampleLocations, limits.maxImageDimension2D, limits.maxFramebufferWidth,
        limits.maxFramebufferHeight);
    EXPECT(limits.framebufferColorSampleCounts == (VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT));
    // 4x images cannot be sampled.
    EXPECT(!(limits.sampledImageColorSampleCounts & VK_SAMPLE_COUNT_4_BIT));
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(env.physical, FORMAT, &format);
    std::printf("  RGBA8 optimal=0x%x linear=0x%x\n", format.optimalTilingFeatures,
        format.linearTilingFeatures);
    EXPECT(format.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    EXPECT(format.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT);
    // A resolve destination's tiling must support colour attachments. With
    // maintenance1 the transfer feature bits matter too.
    EXPECT(format.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    EXPECT(format.linearTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT);
    EXPECT(format.linearTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
    struct Query { VkImageTiling tiling; VkImageUsageFlags usage; bool four, required; };
    const Query queries[] = {
        {VK_IMAGE_TILING_OPTIMAL, ATTACHMENT_USAGE, true, true},
        {VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, true, true},
        {VK_IMAGE_TILING_LINEAR, DESTINATION_USAGE, false, true},
        {VK_IMAGE_TILING_OPTIMAL, ATTACHMENT_USAGE | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, false},
        {VK_IMAGE_TILING_OPTIMAL, ATTACHMENT_USAGE | VK_IMAGE_USAGE_SAMPLED_BIT, false, false},
        {VK_IMAGE_TILING_OPTIMAL, ATTACHMENT_USAGE | VK_IMAGE_USAGE_STORAGE_BIT, false, false},
        {VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, false, false},
    };
    for (const Query &q : queries) {
        VkImageFormatProperties image{};
        const VkResult status = vkGetPhysicalDeviceImageFormatProperties(env.physical, FORMAT,
            VK_IMAGE_TYPE_2D, q.tiling, q.usage, 0, &image);
        std::printf("  tiling=%d usage=0x%x: result=%d sampleCounts=0x%x extent=%ux%u "
            "maxResourceSize=%llu\n", int(q.tiling), q.usage, int(status),
            status ? 0 : image.sampleCounts, status ? 0 : image.maxExtent.width,
            status ? 0 : image.maxExtent.height,
            (unsigned long long)(status ? 0 : image.maxResourceSize));
        if (q.required) {
            EXPECT(status == VK_SUCCESS && (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
            EXPECT(!!(image.sampleCounts & VK_SAMPLE_COUNT_4_BIT) == q.four);
        } else {
            EXPECT(status != VK_SUCCESS || !(image.sampleCounts & VK_SAMPLE_COUNT_4_BIT));
        }
        if (q.four) {
            EXPECT(image.maxExtent.width >= 1024 && image.maxExtent.height >= 1024);
            Image created = create_image(env, 1024, 1024, VK_SAMPLE_COUNT_4_BIT, false);
            VkMemoryRequirements requirements{};
            vkGetImageMemoryRequirements(env.device, created.image, &requirements);
            std::printf("  1024x1024 4x requires %llu bytes\n",
                (unsigned long long)requirements.size);
            EXPECT(requirements.size >= 1024ull * 1024 * 16);
            EXPECT(requirements.size <= image.maxResourceSize);
            destroy_image(env, created);
        }
    }
}

static void run_resolve(Env &env)
{
    const uint32_t extents[][2] = {{64, 64}, {37, 23}, {1024, 1024}};
    for (const auto &extent : extents) {
        Scene scene = create_scene(env, extent[0], extent[1]);
        Image destination = create_image(env, extent[0], extent[1], VK_SAMPLE_COUNT_1_BIT, true);
        Model model(extent[0], extent[1]);
        model.clear(CLEARED);
        model.draw(first_triangle(extent[0], extent[1]));
        model.draw(second_triangle(extent[0], extent[1]));
        std::printf("  %ux%u: %u pixels with unlike samples\n", extent[0], extent[1], model.mixed());
        run(env, [&](VkCommandBuffer command) {
            begin_pass(command, scene, false);
            draw_triangle(env, command, scene, 0);
            draw_triangle(env, command, scene, 1);
            vkCmdEndRenderPass(command);
            resolve(command, scene.color, destination, whole(destination), false);
        });
        char what[32];
        std::snprintf(what, sizeof(what), "resolve %ux%u", extent[0], extent[1]);
        compare(what, model, destination, whole(destination));
        destroy_image(env, destination);
        destroy_scene(env, scene);
    }
}

static void run_resolve2(Env &env)
{
    Scene scene = create_scene(env, 64, 48);
    Image copy2 = create_image(env, 83, 61, VK_SAMPLE_COUNT_1_BIT, true);
    Image core = create_image(env, 83, 61, VK_SAMPLE_COUNT_1_BIT, true);
    Model model(64, 48);
    model.clear(CLEARED);
    model.draw(first_triangle(64, 48));
    model.draw(second_triangle(64, 48));
    // Different source and destination offsets; the destinations do not touch.
    const std::vector<Region> regions{{3, 2, 47, 31, 33, 29}, {29, 17, 5, 7, 31, 19},
        {0, 0, 1, 40, 17, 13}};
    run(env, [&](VkCommandBuffer command) {
        begin_pass(command, scene, false);
        draw_triangle(env, command, scene, 0);
        draw_triangle(env, command, scene, 1);
        vkCmdEndRenderPass(command);
        resolve(command, scene.color, copy2, regions, true);
        // The source keeps its samples through a resolve.
        resolve(command, scene.color, core, regions, false);
    });
    compare("vkCmdResolveImage2KHR regions", model, copy2, regions);
    compare("vkCmdResolveImage regions", model, core, regions);
    // A later submission of the 2KHR form alone, over the whole source.
    Image again = create_image(env, 64, 48, VK_SAMPLE_COUNT_1_BIT, true);
    run(env, [&](VkCommandBuffer command) {
        resolve(command, scene.color, again, whole(again), true);
    });
    compare("vkCmdResolveImage2KHR whole, later submission", model, again, whole(again));
    destroy_image(env, again);
    destroy_image(env, core);
    destroy_image(env, copy2);
    destroy_scene(env, scene);
}

static void run_load(Env &env)
{
    Scene scene = create_scene(env, 64, 64);
    Image before = create_image(env, 64, 64, VK_SAMPLE_COUNT_1_BIT, true);
    Image after = create_image(env, 64, 64, VK_SAMPLE_COUNT_1_BIT, true);
    Model model(64, 64);
    model.clear(CLEARED);
    model.draw(first_triangle(64, 64));
    run(env, [&](VkCommandBuffer command) {
        begin_pass(command, scene, false);
        draw_triangle(env, command, scene, 0);
        vkCmdEndRenderPass(command);
        resolve(command, scene.color, before, whole(before), false);
    });
    compare("first pass", model, before, whole(before));
    model.draw(second_triangle(64, 64));
    run(env, [&](VkCommandBuffer command) {
        begin_pass(command, scene, true);
        draw_triangle(env, command, scene, 1);
        vkCmdEndRenderPass(command);
        resolve(command, scene.color, after, whole(after), false);
    });
    compare("loading pass in a later submission", model, after, whole(after));
    destroy_image(env, after);
    destroy_image(env, before);
    destroy_scene(env, scene);
}

static void run_clear(Env &env)
{
    Scene scene = create_scene(env, 64, 40);
    Image destination = create_image(env, 64, 40, VK_SAMPLE_COUNT_1_BIT, true);
    const uint32_t x = 9, y = 7, width = 38, height = 23;
    Model model(64, 40);
    model.clear(CLEARED);
    model.draw(first_triangle(64, 40));
    model.clear(PATCH, x, y, width, height);
    model.draw(second_triangle(64, 40));
    run(env, [&](VkCommandBuffer command) {
        begin_pass(command, scene, false);
        draw_triangle(env, command, scene, 0);
        VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        for (unsigned c = 0; c < 4; ++c)
            attachment.clearValue.color.float32[c] = PATCH.c[c] / 255.0f;
        const VkClearRect rect{{{int32_t(x), int32_t(y)}, {width, height}}, 0, 1};
        vkCmdClearAttachments(command, 1, &attachment, 1, &rect);
        draw_triangle(env, command, scene, 1);
        vkCmdEndRenderPass(command);
        resolve(command, scene.color, destination, whole(destination), false);
    });
    compare("draw, rectangle clear, draw", model, destination, whole(destination));
    destroy_image(env, destination);
    destroy_scene(env, scene);
}

static void copy_to_buffer(VkCommandBuffer command, const Image &source, const Buffer &buffer)
{
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {source.width, source.height, 1};
    vkCmdCopyImageToBuffer(command, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        buffer.buffer, 1, &region);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
        1, &barrier, 0, nullptr, 0, nullptr);
}

static void run_subpass(Env &env)
{
    const uint32_t extents[][2] = {{64, 64}, {61, 35}};
    for (const auto &extent : extents) {
        Scene scene = create_scene(env, extent[0], extent[1], true);
        const VkDeviceSize bytes = VkDeviceSize(extent[0]) * extent[1] * 4;
        Buffer readback = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_DST_BIT, bytes);
        std::memset(readback.data, GUARD, static_cast<size_t>(bytes));
        Model model(extent[0], extent[1]);
        model.clear(CLEARED);
        model.draw(first_triangle(extent[0], extent[1]));
        model.draw(second_triangle(extent[0], extent[1]));
        run(env, [&](VkCommandBuffer command) {
            begin_pass(command, scene, false);
            draw_triangle(env, command, scene, 0);
            draw_triangle(env, command, scene, 1);
            vkCmdEndRenderPass(command);
            copy_to_buffer(command, scene.single, readback);
        });
        char what[40];
        std::snprintf(what, sizeof(what), "subpass resolve %ux%u", extent[0], extent[1]);
        compare(what, model, readback.data, extent[0] * 4ull, extent[0], extent[1],
            {{0, 0, 0, 0, extent[0], extent[1]}});
        destroy_buffer(env, readback);
        destroy_scene(env, scene);
    }
}

// ------------------------------------------------------------------ setup --
static void open_instance(Env &env)
{
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    // VK_KHR_copy_commands2 depends on it on a 1.0 instance.
    {
        uint32_t count = 0;
        OK(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr));
        std::vector<VkExtensionProperties> offered(count);
        OK(vkEnumerateInstanceExtensionProperties(nullptr, &count, offered.data()));
        bool found = false;
        for (const auto &item : offered)
            found |= !std::strcmp(item.extensionName,
                VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
        NEED(found);
    }
    std::vector<const char *> names{VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (direct_icd) {
        std::memcpy(&driver.pfnGetInstanceProcAddr, &direct_icd, sizeof(direct_icd));
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        info.pNext = &list;
        names.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
    }
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    OK(vkCreateInstance(&info, nullptr, &env.instance));
#define LOAD(name) load(name, get_instance_proc(env.instance, #name)); NEED(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 0;
    OK(vkEnumeratePhysicalDevices(env.instance, &count, nullptr));
    NEED(count == 1);
    OK(vkEnumeratePhysicalDevices(env.instance, &count, &env.physical));
    VkQueueFamilyProperties families[16];
    vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &count, nullptr);
    NEED(count && count <= 16);
    vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &count, families);
    const VkQueueFlags needed = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT;
    for (env.family = 0; env.family < count; ++env.family)
        if ((families[env.family].queueFlags & needed) == needed) break;
    NEED(env.family < count);
}

static VkShaderModule load_shader(Env &env, const char *name)
{
    static uint32_t words[4096];
    FILE *file = std::fopen(name, "rb");
    NEED(file);
    const size_t bytes = std::fread(words, 1, sizeof(words), file);
    std::fclose(file);
    NEED(bytes && !(bytes % 4) && bytes < sizeof(words));
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = words;
    VkShaderModule out = VK_NULL_HANDLE;
    OK(vkCreateShaderModule(env.device, &info, nullptr, &out));
    return out;
}

// One uniform buffer with the two triangle colours at aligned offsets, a set
// for each, and the pipeline layout that takes one of them.
static void create_colors(Env &env)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    const VkDeviceSize alignment = properties.limits.minUniformBufferOffsetAlignment;
    NEED(alignment >= 1);
    const VkDeviceSize stride = (16 + alignment - 1) / alignment * alignment;
    need_limits(env, 1, 1);
    const Buffer buffer = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, stride + 16);
    env.color_buffer = buffer.buffer;
    env.color_memory = buffer.memory;
    const Color *wanted[2] = {&FIRST, &SECOND};
    for (unsigned i = 0; i < 2; ++i) {
        float value[4];
        for (unsigned c = 0; c < 4; ++c) value[c] = wanted[i]->c[c] / 255.0f;
        std::memcpy(buffer.data + i * stride, value, sizeof(value));
    }
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_layout{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_layout.bindingCount = 1;
    set_layout.pBindings = &binding;
    OK(vkCreateDescriptorSetLayout(env.device, &set_layout, nullptr, &env.set_layout));
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &env.set_layout;
    OK(vkCreatePipelineLayout(env.device, &layout, nullptr, &env.layout));
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = 2;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    OK(vkCreateDescriptorPool(env.device, &pool, nullptr, &env.descriptors));
    const VkDescriptorSetLayout layouts[2] = {env.set_layout, env.set_layout};
    VkDescriptorSetAllocateInfo sets{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sets.descriptorPool = env.descriptors;
    sets.descriptorSetCount = 2;
    sets.pSetLayouts = layouts;
    OK(vkAllocateDescriptorSets(env.device, &sets, env.colors));
    for (unsigned i = 0; i < 2; ++i) {
        const VkDescriptorBufferInfo range{env.color_buffer, i * stride, 16};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = env.colors[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &range;
        vkUpdateDescriptorSets(env.device, 1, &write, 0, nullptr);
    }
}

static void create_device(Env &env)
{
    uint32_t count = 0;
    OK(vkEnumerateDeviceExtensionProperties(env.physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> offered(count);
    OK(vkEnumerateDeviceExtensionProperties(env.physical, nullptr, &count, offered.data()));
    // This driver makes a linear transfer image, the resolve destination here,
    // only with VK_KHR_maintenance1 enabled.
    const char *const extensions[] = {VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME,
        VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    for (const char *wanted : extensions) {
        bool found = false;
        for (const auto &item : offered) found |= !std::strcmp(item.extensionName, wanted);
        NEED(found);
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = env.family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 2;
    info.ppEnabledExtensionNames = extensions;
    OK(vkCreateDevice(env.physical, &info, nullptr, &env.device));
#define LOAD(name) load(name, vkGetDeviceProcAddr(env.device, #name)); NEED(name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    load(resolve2, vkGetDeviceProcAddr(env.device, "vkCmdResolveImage2KHR"));
    NEED(resolve2);
    vkGetDeviceQueue(env.device, env.family, 0, &env.queue);
    NEED(env.queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = env.family;
    OK(vkCreateCommandPool(env.device, &pool, nullptr, &env.pool));
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(env.device, &fence, nullptr, &env.fence));
    env.vertex = load_shader(env, "vertex.spv");
    env.fragment = load_shader(env, "uniform.spv");
    create_colors(env);
}

static void destroy_device(Env &env)
{
    vkDestroyDescriptorPool(env.device, env.descriptors, nullptr);
    vkDestroyPipelineLayout(env.device, env.layout, nullptr);
    vkDestroyDescriptorSetLayout(env.device, env.set_layout, nullptr);
    vkDestroyBuffer(env.device, env.color_buffer, nullptr);
    vkFreeMemory(env.device, env.color_memory, nullptr);
    vkDestroyShaderModule(env.device, env.vertex, nullptr);
    vkDestroyShaderModule(env.device, env.fragment, nullptr);
    vkDestroyFence(env.device, env.fence, nullptr);
    vkDestroyCommandPool(env.device, env.pool, nullptr);
    vkDestroyDevice(env.device, nullptr);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv,
            {1, {"limits", "resolve", "resolve2", "load", "clear", "subpass"}, true}, args))
        return vulkan_probe::finish("arguments", 2);
    if (probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    const char *only = args.only, *icd_path = args.icd;
    if (icd_path) {
        const HMODULE icd = LoadLibraryA(icd_path);
        if (!icd)
            return vulkan_probe::finish("vulkan setup", 2);
        const FARPROC entry = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        if (!entry)
            return vulkan_probe::finish("vulkan setup", 2);
        std::memcpy(&direct_icd, &entry, sizeof(entry));
    }
    const HMODULE loader = LoadLibraryA(args.positional[0]);
    if (!loader)
        return vulkan_probe::finish("vulkan setup", 2);
    const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
    if (!raw)
        return vulkan_probe::finish("vulkan setup", 2);
    std::memcpy(&get_instance_proc, &raw, sizeof(raw));
#define LOAD(name) load(name, get_instance_proc(VK_NULL_HANDLE, #name)); NEED(name);
    GLOBAL_FUNCTIONS(LOAD)
#undef LOAD
    unsigned groups = 0;
    const auto group = [&](const char *name, void (*body)(Env &)) {
        if (only && std::strcmp(only, name)) return;
        const unsigned before_checks = checks, before = failures;
        Env env;
        open_instance(env);
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(env.physical, &properties);
        std::printf("group %s device=%s\n", name, properties.deviceName);
        create_device(env);
        body(env);
        destroy_device(env);
        vkDestroyInstance(env.instance, nullptr);
        ++groups;
        if (failures != before) ++group_failures;
        std::printf("%s group %s checks=%u failures=%u\n", failures == before ? "PASS" : "FAIL",
            name, checks - before_checks, failures - before);
    };
    group("limits", run_limits);
    group("resolve", run_resolve);
    group("resolve2", run_resolve2);
    group("load", run_load);
    group("clear", run_clear);
    group("subpass", run_subpass);
    NEED(groups);
    if (failures)
        std::printf("RESULT FAIL: %u groups, %u checks, %u failures\n", groups, checks, failures);
    else
        std::printf("RESULT PASS: %u groups, %u checks\n", groups, checks);
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
}
