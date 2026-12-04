// SPDX-License-Identifier: MIT
// Native checks of graphics limits at the values the driver reports, through the
// Vulkan loader and the installed ICD on a graphics adapter.
//
//   test_vulkan_limit_values_native.exe <vulkan-1.dll> [--only=<group>] [--icd=<icd.dll>]
//
// vertex.spv, uniform.spv, uniform-range-fragment.spv and
// uniform-tail-fragment.spv (tests/spirv/) must be in the working directory. Every pixel of every image is compared with the
// expected one.
//
// Groups:
//   report          prints every graphics limit these runners rely on beside the
//                   Vulkan 1.0 required value. Only the four limits below are
//                   checked; the rest are printed, not claimed.
//   indirect-count  vkCmdDrawIndirect with drawCount = maxDrawIndirectCount, in
//                   one call: record i covers pixel i alone of a 256x256 target.
//   index-value     32-bit indices up to maxDrawIndexedIndexValue, brought back
//                   to the vertex buffer by a negative vertexOffset.
//   uniform-range   a descriptor range of maxUniformBufferRange bytes; the
//                   fragment shader adds its first and its last vec4.
//   uniform-offset  descriptor offsets at multiples of
//                   minUniformBufferOffsetAlignment, the smallest being one.
//   uniform-buffers buffers of any size and ranges of any length up to
//                   maxUniformBufferRange: a 65540-byte buffer with a 1000-byte
//                   range, a range of exactly the maximum in a longer buffer, a
//                   1000-byte buffer, a buffer that also holds the vertices, and
//                   a range the GPU rewrites earlier in the same command buffer.
#define VK_NO_PROTOTYPES
#include "vulkan_native_probe.hpp"
#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

static unsigned checks, failures;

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
    X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceImageFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateRenderPass) \
    X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) \
    X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence) \
    X(vkResetFences) X(vkWaitForFences) X(vkQueueSubmit) X(vkCmdPipelineBarrier) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdBindDescriptorSets) \
    X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdDrawIndirect) X(vkCmdCopyImageToBuffer) \
    X(vkCmdUpdateBuffer)

static PFN_vkGetInstanceProcAddr get_instance_proc;
static PFN_vkGetInstanceProcAddr direct_icd; // --icd
#define DECLARE(name) static PFN_##name name;
GLOBAL_FUNCTIONS(DECLARE)
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE

// 65535 indirect draws are 65535 separate submissions to the GPU in this driver.
static const uint64_t FENCE_NS = 900000000000ull;
static const VkImageUsageFlags USAGE =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
static const uint8_t CLEARED[4] = {10, 20, 30, 40};

template <class T> static void load(T &out, PFN_vkVoidFunction in)
{
    std::memcpy(&out, &in, sizeof(out));
}

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr;
};

struct Env {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkShaderModule vertex = VK_NULL_HANDLE, flat = VK_NULL_HANDLE, ends = VK_NULL_HANDLE,
        tail = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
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
    info.allocationSize = requirements.size;
    VkDeviceMemory out = VK_NULL_HANDLE;
    OK(vkAllocateMemory(env.device, &info, nullptr, &out));
    return out;
}

static Buffer create_buffer(Env &env, VkBufferUsageFlags usage, VkDeviceSize bytes)
{
    Buffer out;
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

// A square linear colour target with one pipeline and a readback buffer.
struct Target {
    uint32_t extent = 0;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    Buffer readback;
};

// Every limit and format feature the target, pipeline and descriptors rely on.
static void need_limits(Env &env, uint32_t extent)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    const VkPhysicalDeviceLimits &limits = properties.limits;
    NEED(limits.maxVertexInputAttributes >= 1 && limits.maxVertexInputBindings >= 1 &&
        limits.maxVertexInputBindingStride >= 16 && limits.maxVertexOutputComponents >= 8);
    NEED(limits.maxViewports >= 1 && extent <= limits.maxViewportDimensions[0] &&
        extent <= limits.maxViewportDimensions[1] && limits.viewportBoundsRange[0] <= 0 &&
        float(extent) <= limits.viewportBoundsRange[1]);
    NEED(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1);
    NEED(limits.maxBoundDescriptorSets >= 1 && limits.maxPerStageDescriptorUniformBuffers >= 1 &&
        limits.maxDescriptorSetUniformBuffers >= 1 && limits.maxPerStageResources >= 2 &&
        limits.maxUniformBufferRange >= 16);
    NEED(extent <= limits.maxImageDimension2D && extent <= limits.maxFramebufferWidth &&
        extent <= limits.maxFramebufferHeight && limits.maxFramebufferLayers >= 1 &&
        (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
        limits.maxMemoryAllocationCount >= 32);
    VkFormatProperties position{}, color{};
    vkGetPhysicalDeviceFormatProperties(env.physical, VK_FORMAT_R32G32B32A32_SFLOAT, &position);
    NEED(position.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    vkGetPhysicalDeviceFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM, &color);
    NEED(color.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkImageFormatProperties image{};
    OK(vkGetPhysicalDeviceImageFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, USAGE, 0, &image));
    NEED(extent <= image.maxExtent.width && extent <= image.maxExtent.height &&
        image.maxMipLevels >= 1 && image.maxArrayLayers >= 1 &&
        (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
}

static Target create_target(Env &env, uint32_t extent, VkShaderModule fragment)
{
    need_limits(env, extent);
    Target out;
    out.extent = extent;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {extent, extent, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = USAGE;
    OK(vkCreateImage(env.device, &info, nullptr, &out.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(env.device, out.image, &requirements);
    out.memory = allocate(env, requirements);
    OK(vkBindImageMemory(env.device, out.image, out.memory, 0));
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = out.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = info.format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    OK(vkCreateImageView(env.device, &view, nullptr, &out.view));
    VkAttachmentDescription attachment{};
    attachment.format = info.format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    pass.dependencyCount = 2;
    pass.pDependencies = dependencies;
    OK(vkCreateRenderPass(env.device, &pass, nullptr, &out.pass));
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = out.pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &out.view;
    framebuffer.width = framebuffer.height = extent;
    framebuffer.layers = 1;
    OK(vkCreateFramebuffer(env.device, &framebuffer, nullptr, &out.framebuffer));
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto &stage : stages)
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = env.vertex;
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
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
    const VkViewport viewport{0, 0, float(extent), float(extent), 0, 1};
    const VkRect2D scissor{{0, 0}, {extent, extent}};
    VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    views.viewportCount = views.scissorCount = 1;
    views.pViewports = &viewport;
    views.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline.stageCount = 2;
    pipeline.pStages = stages;
    pipeline.pVertexInputState = &input;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &views;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &multisample;
    pipeline.pColorBlendState = &blend;
    pipeline.layout = env.layout;
    pipeline.renderPass = out.pass;
    pipeline.basePipelineIndex = -1;
    OK(vkCreateGraphicsPipelines(env.device, VK_NULL_HANDLE, 1, &pipeline, nullptr,
        &out.pipeline));
    out.readback = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VkDeviceSize(extent) * extent * 4);
    return out;
}

static void destroy_target(Env &env, Target &target)
{
    destroy_buffer(env, target.readback);
    vkDestroyPipeline(env.device, target.pipeline, nullptr);
    vkDestroyFramebuffer(env.device, target.framebuffer, nullptr);
    vkDestroyRenderPass(env.device, target.pass, nullptr);
    vkDestroyImageView(env.device, target.view, nullptr);
    vkDestroyImage(env.device, target.image, nullptr);
    vkFreeMemory(env.device, target.memory, nullptr);
}

// A descriptor set showing [offset, offset + range) of a uniform buffer.
static VkDescriptorSet create_set(Env &env, const Buffer &buffer, VkDeviceSize offset,
    VkDeviceSize range)
{
    VkDescriptorSetAllocateInfo allocate_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate_info.descriptorPool = env.descriptors;
    allocate_info.descriptorSetCount = 1;
    allocate_info.pSetLayouts = &env.set_layout;
    VkDescriptorSet out = VK_NULL_HANDLE;
    OK(vkAllocateDescriptorSets(env.device, &allocate_info, &out));
    const VkDescriptorBufferInfo info{buffer.buffer, offset, range};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = out;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo = &info;
    vkUpdateDescriptorSets(env.device, 1, &write, 0, nullptr);
    return out;
}

static void put_color(uint8_t *at, int r, int g, int b, int a)
{
    const float value[4] = {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
    std::memcpy(at, value, sizeof(value));
}

// The two triangles of the pixel rectangle [x0, x1) x [y0, y1).
static void rectangle(float (*out)[4], uint32_t extent, int x0, int y0, int x1, int y1)
{
    const float a = x0 * 2.0f / extent - 1, b = y0 * 2.0f / extent - 1;
    const float c = x1 * 2.0f / extent - 1, d = y1 * 2.0f / extent - 1;
    const float corners[6][4] = {{a, b, 0, 1}, {c, b, 0, 1}, {a, d, 0, 1},
        {a, d, 0, 1}, {c, b, 0, 1}, {c, d, 0, 1}};
    std::memcpy(out, corners, sizeof(corners));
}

struct Expected {
    uint32_t extent;
    std::vector<uint8_t> pixels;
    explicit Expected(uint32_t size) : extent(size), pixels(size_t(size) * size * 4)
    {
        for (size_t p = 0; p < pixels.size(); ++p) pixels[p] = CLEARED[p % 4];
    }
    void set(uint32_t x, uint32_t y, const uint8_t color[4])
    {
        std::memcpy(&pixels[(size_t(y) * extent + x) * 4], color, 4);
    }
    void fill(int x0, int y0, int x1, int y1, const uint8_t color[4])
    {
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) set(x, y, color);
    }
};

// One render pass around "draws", a copy to the readback buffer, and a wait for
// the fence. The result of ending or submitting the command buffer comes back.
static VkResult submit_pass(Env &env, Target &target,
    const std::function<void(VkCommandBuffer)> &draws,
    const std::function<void(VkCommandBuffer)> &before = {})
{
    std::memset(target.readback.data, 0x5a, size_t(target.extent) * target.extent * 4);
    VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_info.commandPool = env.pool;
    allocate_info.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(env.device, &allocate_info, &command));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    OK(vkBeginCommandBuffer(command, &begin));
    if (before) before(command);
    VkClearValue clear{};
    for (int c = 0; c < 4; ++c) clear.color.float32[c] = CLEARED[c] / 255.0f;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = target.pass;
    pass.framebuffer = target.framebuffer;
    pass.renderArea = {{0, 0}, {target.extent, target.extent}};
    pass.clearValueCount = 1;
    pass.pClearValues = &clear;
    vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, target.pipeline);
    draws(command);
    vkCmdEndRenderPass(command);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {target.extent, target.extent, 1};
    vkCmdCopyImageToBuffer(command, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        target.readback.buffer, 1, &region);
    const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
        1, &host, 0, nullptr, 0, nullptr);
    VkResult result = vkEndCommandBuffer(command);
    if (result != VK_SUCCESS) return result;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    result = vkQueueSubmit(env.queue, 1, &submit, env.fence);
    if (result != VK_SUCCESS) return result;
    result = vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, FENCE_NS);
    if (result == VK_SUCCESS) result = vkResetFences(env.device, 1, &env.fence);
    return result;
}

static unsigned compare(const char *what, const Target &target, const Expected &want)
{
    unsigned wrong = 0;
    for (size_t p = 0; p < want.pixels.size(); p += 4)
        if (std::memcmp(target.readback.data + p, &want.pixels[p], 4) && !wrong++) {
            const uint8_t *got = target.readback.data + p, *expected = &want.pixels[p];
            std::printf("  %s first wrong pixel (%u,%u): got %u,%u,%u,%u want %u,%u,%u,%u\n", what,
                unsigned(p / 4 % target.extent), unsigned(p / 4 / target.extent), got[0], got[1],
                got[2], got[3], expected[0], expected[1], expected[2], expected[3]);
        }
    std::printf("  %s: %u wrong pixels\n", what, wrong);
    return wrong;
}

static void run_and_compare(Env &env, const char *what, Target &target,
    const std::function<void(VkCommandBuffer)> &draws, const Expected &want,
    const std::function<void(VkCommandBuffer)> &before = {})
{
    const VkResult result = submit_pass(env, target, draws, before);
    if (result != VK_SUCCESS) std::printf("  %s: result %d\n", what, int(result));
    EXPECT(result == VK_SUCCESS);
    if (result == VK_SUCCESS) EXPECT(!compare(what, target, want));
}

static void bind(Env &env, VkCommandBuffer command, const Buffer &vertices, VkDescriptorSet set)
{
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(command, 0, 1, &vertices.buffer, &offset);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, env.layout, 0, 1, &set, 0,
        nullptr);
}

// ---------------------------------------------------------------- groups --
static VkPhysicalDeviceLimits reported(Env &env)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    return properties.limits;
}

static void line(const char *name, long long value, const char *relation, long long required)
{
    const bool meets = relation[0] == '>' ? value >= required : value <= required;
    std::printf("  limit %-38s %12lld  required %s %lld  %s\n", name, value, relation, required,
        meets ? "meets" : "BELOW");
}

static void run_report(Env &env)
{
    const VkPhysicalDeviceLimits l = reported(env);
#define AT_LEAST(field, required) line(#field, l.field, ">=", required)
    // The four limits the other groups check.
    AT_LEAST(maxDrawIndirectCount, 65535);
    AT_LEAST(maxDrawIndexedIndexValue, 16777215);
    AT_LEAST(maxUniformBufferRange, 16384);
    line("minUniformBufferOffsetAlignment", (long long)l.minUniformBufferOffsetAlignment, "<=", 256);
    EXPECT(l.maxDrawIndirectCount >= 65535);
    EXPECT(l.maxDrawIndexedIndexValue >= 16777215u);
    EXPECT(l.maxUniformBufferRange >= 16384);
    EXPECT(l.minUniformBufferOffsetAlignment >= 1 && l.minUniformBufferOffsetAlignment <= 256 &&
        !(l.minUniformBufferOffsetAlignment & (l.minUniformBufferOffsetAlignment - 1)));
    // Printed only: every other graphics limit these runners rely on.
    AT_LEAST(maxPushConstantsSize, 128);
    AT_LEAST(maxImageDimension2D, 4096);
    AT_LEAST(maxFramebufferWidth, 4096);
    AT_LEAST(maxFramebufferHeight, 4096);
    AT_LEAST(maxFramebufferLayers, 256);
    line("maxViewportDimensions[0]", l.maxViewportDimensions[0], ">=", 4096);
    line("maxViewportDimensions[1]", l.maxViewportDimensions[1], ">=", 4096);
    line("viewportBoundsRange[0]", (long long)l.viewportBoundsRange[0], "<=", -8192);
    line("viewportBoundsRange[1]", (long long)l.viewportBoundsRange[1], ">=", 8191);
    AT_LEAST(maxViewports, 1);
    AT_LEAST(maxColorAttachments, 4);
    AT_LEAST(maxFragmentOutputAttachments, 4);
    AT_LEAST(maxVertexInputAttributes, 16);
    AT_LEAST(maxVertexInputBindings, 16);
    AT_LEAST(maxVertexInputBindingStride, 2048);
    AT_LEAST(maxVertexOutputComponents, 64);
    AT_LEAST(maxBoundDescriptorSets, 4);
    AT_LEAST(maxPerStageDescriptorUniformBuffers, 12);
    AT_LEAST(maxDescriptorSetUniformBuffers, 72);
    AT_LEAST(maxPerStageResources, 128);
    AT_LEAST(maxMemoryAllocationCount, 4096);
#undef AT_LEAST
}

static void run_indirect_count(Env &env)
{
    const uint32_t extent = 256, count = reported(env).maxDrawIndirectCount;
    // One pixel is left over, so a draw too many would show.
    NEED(count >= 1 && count < extent * extent);
    Target target = create_target(env, extent, env.flat);
    Buffer vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        VkDeviceSize(count) * 3 * 16);
    Buffer records = create_buffer(env, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
        VkDeviceSize(count) * sizeof(VkDrawIndirectCommand));
    Buffer colors = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 16);
    put_color(colors.data, 200, 100, 50, 255);
    const uint8_t color[4] = {200, 100, 50, 255};
    Expected want(extent);
    auto *vertex = reinterpret_cast<float (*)[4]>(vertices.data);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t x = i % extent, y = i / extent;
        // In sixteenths: (2,2) (15,2) (2,15) holds this pixel's centre and no other.
        const int corner[3][2] = {{2, 2}, {15, 2}, {2, 15}};
        for (unsigned v = 0; v < 3; ++v) {
            vertex[i * 3 + v][0] = (x + corner[v][0] / 16.0f) * 2 / extent - 1;
            vertex[i * 3 + v][1] = (y + corner[v][1] / 16.0f) * 2 / extent - 1;
            vertex[i * 3 + v][2] = 0;
            vertex[i * 3 + v][3] = 1;
        }
        const VkDrawIndirectCommand record{3, 1, i * 3, 0};
        std::memcpy(records.data + i * sizeof(record), &record, sizeof(record));
        want.set(x, y, color);
    }
    const VkDescriptorSet set = create_set(env, colors, 0, 16);
    const DWORD started = GetTickCount();
    run_and_compare(env, "one vkCmdDrawIndirect of maxDrawIndirectCount records", target,
        [&](VkCommandBuffer command) {
            bind(env, command, vertices, set);
            vkCmdDrawIndirect(command, records.buffer, 0, count, sizeof(VkDrawIndirectCommand));
        }, want);
    std::printf("  drawCount=%u took %lu ms\n", count, (unsigned long)(GetTickCount() - started));
    destroy_buffer(env, colors);
    destroy_buffer(env, records);
    destroy_buffer(env, vertices);
    destroy_target(env, target);
}

static void run_index_value(Env &env)
{
    const uint32_t last = reported(env).maxDrawIndexedIndexValue;
    NEED(last >= 6 && last <= 0x7fffffffu);
    Target target = create_target(env, 64, env.flat);
    Buffer vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 96);
    rectangle(reinterpret_cast<float (*)[4]>(vertices.data), 64, 5, 9, 41, 33);
    Buffer indices = create_buffer(env, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, 24);
    for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t value = last - 5 + i;
        std::memcpy(indices.data + i * 4, &value, 4);
    }
    Buffer colors = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 16);
    put_color(colors.data, 10, 220, 90, 255);
    const uint8_t color[4] = {10, 220, 90, 255};
    Expected want(64);
    want.fill(5, 9, 41, 33, color);
    const VkDescriptorSet set = create_set(env, colors, 0, 16);
    run_and_compare(env, "six 32-bit indices ending at maxDrawIndexedIndexValue", target,
        [&](VkCommandBuffer command) {
            bind(env, command, vertices, set);
            vkCmdBindIndexBuffer(command, indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(command, 6, 1, 0, -int32_t(last - 5), 0);
        }, want);
    std::printf("  indices %u..%u, vertexOffset %d\n", last - 5, last, -int32_t(last - 5));
    destroy_buffer(env, colors);
    destroy_buffer(env, indices);
    destroy_buffer(env, vertices);
    destroy_target(env, target);
}

static void run_uniform_range(Env &env)
{
    const uint32_t range = reported(env).maxUniformBufferRange;
    NEED(range >= 32 && !(range % 16) && range <= (16u << 20));
    // uniform-range-fragment.spv reads the vec4 at byte 65520.
    NEED(range == 65536);
    Target target = create_target(env, 64, env.ends);
    Buffer vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 96);
    rectangle(reinterpret_cast<float (*)[4]>(vertices.data), 64, 3, 4, 50, 58);
    Buffer uniform = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, range);
    for (uint32_t at = 0; at < range; at += 16) put_color(uniform.data + at, 1, 1, 1, 1);
    put_color(uniform.data, 3, 100, 7, 128);
    put_color(uniform.data + range - 16, 200, 20, 90, 127);
    const uint8_t color[4] = {203, 120, 97, 255};
    Expected want(64);
    want.fill(3, 4, 50, 58, color);
    const VkDescriptorSet set = create_set(env, uniform, 0, range);
    run_and_compare(env, "first plus last vec4 of a maxUniformBufferRange range", target,
        [&](VkCommandBuffer command) {
            bind(env, command, vertices, set);
            vkCmdDraw(command, 6, 1, 0, 0);
        }, want);
    destroy_buffer(env, uniform);
    destroy_buffer(env, vertices);
    destroy_target(env, target);
}

static void run_uniform_offset(Env &env)
{
    const VkDeviceSize alignment = reported(env).minUniformBufferOffsetAlignment;
    NEED(alignment >= 1 && alignment <= 256);
    Target target = create_target(env, 64, env.flat);
    Buffer uniform = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 4096);
    for (uint32_t at = 0; at < 4096; at += 16) put_color(uniform.data + at, 1, 1, 1, 1);
    // One, two and the last whole multiple of the alignment in the buffer.
    const VkDeviceSize offsets[3] = {alignment, 2 * alignment, (4096 / alignment - 1) * alignment};
    const uint8_t color[3][4] = {{250, 10, 20, 255}, {30, 240, 40, 255}, {50, 60, 230, 255}};
    Buffer vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 3 * 96);
    Expected want(64);
    VkDescriptorSet sets[3];
    for (unsigned i = 0; i < 3; ++i) {
        put_color(uniform.data + offsets[i], color[i][0], color[i][1], color[i][2], color[i][3]);
        const int x = 2 + int(i) * 20;
        rectangle(reinterpret_cast<float (*)[4]>(vertices.data + i * 96), 64, x, 10, x + 14, 30);
        want.fill(x, 10, x + 14, 30, color[i]);
        sets[i] = create_set(env, uniform, offsets[i], 16);
    }
    std::printf("  offsets %llu %llu %llu\n", (unsigned long long)offsets[0],
        (unsigned long long)offsets[1], (unsigned long long)offsets[2]);
    run_and_compare(env, "three descriptor offsets at multiples of the alignment", target,
        [&](VkCommandBuffer command) {
            for (unsigned i = 0; i < 3; ++i) {
                bind(env, command, vertices, sets[i]);
                vkCmdDraw(command, 6, 1, i * 6, 0);
            }
        }, want);
    destroy_buffer(env, vertices);
    destroy_buffer(env, uniform);
    destroy_target(env, target);
}

static void put_float(uint8_t *at, int value)
{
    const float f = value / 255.0f;
    std::memcpy(at, &f, sizeof(f));
}

// One draw of a rectangle whose colour comes from [offset, offset + range) of a
// uniform buffer of "bytes" bytes, the rest of which holds other values.
struct UniformCase {
    const char *what;
    VkDeviceSize bytes, offset, range;
    VkShaderModule Env::*fragment;
    uint8_t color[4];
};

static void run_uniform_buffers(Env &env)
{
    const VkPhysicalDeviceLimits limits = reported(env);
    const VkDeviceSize alignment = limits.minUniformBufferOffsetAlignment;
    const VkDeviceSize maximum = limits.maxUniformBufferRange;
    NEED(alignment >= 1 && alignment <= 256 && maximum == 65536);
    const VkDeviceSize near_end = (65540 - 1000) / alignment * alignment;
    const UniformCase cases[] = {
        {"65540-byte buffer, 1000-byte range at the last aligned offset that fits", 65540,
            near_end, 1000, &Env::tail, {40, 50, 60, 200}},
        {"65540-byte buffer, 1000-byte range at offset 0", 65540, 0, 1000, &Env::tail,
            {70, 80, 90, 210}},
        {"range of exactly maxUniformBufferRange in a 131072-byte buffer", 131072, alignment,
            maximum, &Env::ends, {203, 120, 97, 255}},
        {"1000-byte buffer, VK_WHOLE_SIZE from one alignment in", 1000, alignment,
            VK_WHOLE_SIZE, &Env::flat, {15, 160, 230, 255}},
        {"20-byte range, no multiple of 16", 4096, alignment, 20, &Env::flat,
            {99, 11, 188, 255}},
    };
    for (const UniformCase &item : cases) {
        NEED(item.offset < item.bytes && (item.range == VK_WHOLE_SIZE ||
            (item.range <= maximum && item.range <= item.bytes - item.offset)));
        const VkDeviceSize length = item.range == VK_WHOLE_SIZE ? item.bytes - item.offset :
            item.range;
        NEED(length <= maximum);
        Target target = create_target(env, 64, env.*(item.fragment));
        Buffer uniform = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, item.bytes);
        for (VkDeviceSize at = 0; at + 4 <= item.bytes; at += 4)
            put_float(uniform.data + at, 1);
        if (item.fragment == &Env::tail) {
            put_color(uniform.data + item.offset, item.color[0], item.color[1], item.color[2], 0);
            put_float(uniform.data + item.offset + 996, item.color[3]);
        } else if (item.fragment == &Env::ends) {
            put_color(uniform.data + item.offset, 3, 100, 7, 128);
            put_color(uniform.data + item.offset + 65520, 200, 20, 90, 127);
        } else {
            put_color(uniform.data + item.offset, item.color[0], item.color[1], item.color[2],
                item.color[3]);
        }
        Buffer vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 96);
        rectangle(reinterpret_cast<float (*)[4]>(vertices.data), 64, 6, 7, 55, 49);
        Expected want(64);
        want.fill(6, 7, 55, 49, item.color);
        const VkDescriptorSet set = create_set(env, uniform, item.offset, item.range);
        run_and_compare(env, item.what, target, [&](VkCommandBuffer command) {
            bind(env, command, vertices, set);
            vkCmdDraw(command, 6, 1, 0, 0);
        }, want);
        destroy_buffer(env, vertices);
        destroy_buffer(env, uniform);
        destroy_target(env, target);
    }
    {
        // One buffer for the vertices and, further in, the uniform data.
        Target target = create_target(env, 64, env.flat);
        Buffer both = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 4096);
        rectangle(reinterpret_cast<float (*)[4]>(both.data), 64, 11, 3, 43, 60);
        put_color(both.data + alignment, 180, 40, 120, 255);
        const uint8_t color[4] = {180, 40, 120, 255};
        Expected want(64);
        want.fill(11, 3, 43, 60, color);
        const VkDescriptorSet set = create_set(env, both, alignment, 16);
        run_and_compare(env, "one buffer holds the vertices and the uniform data", target,
            [&](VkCommandBuffer command) {
                bind(env, command, both, set);
                vkCmdDraw(command, 6, 1, 0, 0);
            }, want);
        destroy_buffer(env, both);
        destroy_target(env, target);
    }
    {
        // The GPU rewrites the range earlier in the same command buffer, so the
        // draw must see what the buffer holds when it runs.
        Target target = create_target(env, 64, env.tail);
        Buffer uniform = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
            VK_BUFFER_USAGE_TRANSFER_DST_BIT, 65540);
        for (VkDeviceSize at = 0; at + 4 <= 65540; at += 4) put_float(uniform.data + at, 1);
        put_color(uniform.data + near_end, 250, 0, 0, 0);
        put_float(uniform.data + near_end + 996, 250);
        uint8_t update[1000];
        for (unsigned at = 0; at < sizeof(update); at += 4) put_float(update + at, 1);
        put_color(update, 20, 220, 130, 0);
        put_float(update + 996, 140);
        Buffer vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 96);
        rectangle(reinterpret_cast<float (*)[4]>(vertices.data), 64, 4, 12, 61, 52);
        const uint8_t color[4] = {20, 220, 130, 140};
        Expected want(64);
        want.fill(4, 12, 61, 52, color);
        const VkDescriptorSet set = create_set(env, uniform, near_end, 1000);
        run_and_compare(env, "range rewritten by vkCmdUpdateBuffer before the draw", target,
            [&](VkCommandBuffer command) {
                bind(env, command, vertices, set);
                vkCmdDraw(command, 6, 1, 0, 0);
            }, want, [&](VkCommandBuffer command) {
                vkCmdUpdateBuffer(command, uniform.buffer, near_end, sizeof(update), update);
                const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_UNIFORM_READ_BIT};
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0,
                    nullptr);
            });
        destroy_buffer(env, vertices);
        destroy_buffer(env, uniform);
        destroy_target(env, target);
    }
}

static void create_device(Env &env, bool multi_draw)
{
    VkPhysicalDeviceFeatures offered{};
    vkGetPhysicalDeviceFeatures(env.physical, &offered);
    VkPhysicalDeviceFeatures enabled{};
    if (multi_draw) {
        NEED(offered.multiDrawIndirect);
        enabled.multiDrawIndirect = VK_TRUE;
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = env.family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.pEnabledFeatures = &enabled;
    OK(vkCreateDevice(env.physical, &info, nullptr, &env.device));
#define LOAD(name) load(name, vkGetDeviceProcAddr(env.device, #name)); NEED(name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    vkGetDeviceQueue(env.device, env.family, 0, &env.queue);
    NEED(env.queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = env.family;
    OK(vkCreateCommandPool(env.device, &pool, nullptr, &env.pool));
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(env.device, &fence, nullptr, &env.fence));
    env.vertex = load_shader(env, "vertex.spv");
    env.flat = load_shader(env, "uniform.spv");
    env.ends = load_shader(env, "uniform-range-fragment.spv");
    env.tail = load_shader(env, "uniform-tail-fragment.spv");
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
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16};
    VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptors.maxSets = 16;
    descriptors.poolSizeCount = 1;
    descriptors.pPoolSizes = &size;
    OK(vkCreateDescriptorPool(env.device, &descriptors, nullptr, &env.descriptors));
}

static void destroy_device(Env &env)
{
    vkDestroyDescriptorPool(env.device, env.descriptors, nullptr);
    vkDestroyPipelineLayout(env.device, env.layout, nullptr);
    vkDestroyDescriptorSetLayout(env.device, env.set_layout, nullptr);
    for (VkShaderModule module : {env.vertex, env.flat, env.ends, env.tail})
        vkDestroyShaderModule(env.device, module, nullptr);
    vkDestroyFence(env.device, env.fence, nullptr);
    vkDestroyCommandPool(env.device, env.pool, nullptr);
    vkDestroyDevice(env.device, nullptr);
}

static void open_instance(Env &env)
{
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    const char *direct = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (direct_icd) {
        uint32_t count = 0;
        OK(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr));
        std::vector<VkExtensionProperties> offered(count);
        OK(vkEnumerateInstanceExtensionProperties(nullptr, &count, offered.data()));
        bool found = false;
        for (const auto &item : offered) found |= !std::strcmp(item.extensionName, direct);
        NEED(found);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &direct_icd, sizeof(direct_icd));
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        info.pNext = &list;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &direct;
    }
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

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv,
            {1, {"report", "indirect-count", "index-value", "uniform-range", "uniform-offset", "uniform-buffers"}, true}, args))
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
    const auto group = [&](const char *name, void (*body)(Env &), bool multi_draw) {
        if (only && std::strcmp(only, name)) return;
        const unsigned before_checks = checks, before = failures;
        Env env;
        open_instance(env);
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(env.physical, &properties);
        std::printf("group %s device=%s\n", name, properties.deviceName);
        if (body == run_report) {
            body(env);
        } else {
            create_device(env, multi_draw);
            body(env);
            destroy_device(env);
        }
        vkDestroyInstance(env.instance, nullptr);
        ++groups;
        std::printf("%s group %s checks=%u failures=%u\n", failures == before ? "PASS" : "FAIL",
            name, checks - before_checks, failures - before);
    };
    group("report", run_report, false);
    group("indirect-count", run_indirect_count, true);
    group("index-value", run_index_value, false);
    group("uniform-range", run_uniform_range, false);
    group("uniform-offset", run_uniform_offset, false);
    group("uniform-buffers", run_uniform_buffers, false);
    NEED(groups);
    if (failures)
        std::printf("RESULT FAIL: %u groups, %u checks, %u failures\n", groups, checks, failures);
    else
        std::printf("RESULT PASS: %u groups, %u checks\n", groups, checks);
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
}
