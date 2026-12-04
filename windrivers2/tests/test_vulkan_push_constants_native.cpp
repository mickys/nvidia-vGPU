// SPDX-License-Identifier: MIT
// Native check of VkPhysicalDeviceLimits::maxPushConstantsSize on a graphics
// adapter, through the Vulkan loader and the installed ICD.
//
//   test_vulkan_push_constants_native.exe <vulkan-1.dll> [--only=<group>] [--icd=<icd.dll>]
//
// push-128-vertex.spv and push-128-fragment.spv (tests/spirv/) must be in the
// working directory. One push constant range of 128 bytes, offset 0, is visible
// to the vertex and the fragment stage. Both stages read all of it: they form
// S, the sum of its eight vec4 words with word i weighted by i + 1. The words
// are whole 256ths, so S is exact. The vertex stage moves a rectangle by
// (S.x + S.z, S.y + S.w) in clip space, and the fragment stage writes S as the
// colour. In 256ths, k = S * 256: the colour channels are k, and the rectangle
// moves (k.x + k.z) / 8 pixels right and (k.y + k.w) / 8 pixels down in a 64x64
// target. Every case keeps both distances whole, so each edge lies on a pixel
// boundary, half a pixel from every sample point. Each whole image is compared
// with that model.
//
// Groups:
//   limits   maxPushConstantsSize, and every other limit and format feature the
//            other groups depend on.
//   words    the full 128 bytes at once; then each of the 32 words changed on
//            its own; then the range written word by word and in two halves.
//   partial  several draws in one command buffer with a partial update between
//            them: the last word, then one vec4 in the middle.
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
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateRenderPass) \
    X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence) \
    X(vkResetFences) X(vkWaitForFences) X(vkQueueSubmit) X(vkCmdPipelineBarrier) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) X(vkCmdPushConstants) X(vkCmdDraw) X(vkCmdCopyImageToBuffer)

static PFN_vkGetInstanceProcAddr get_instance_proc;
static PFN_vkGetInstanceProcAddr direct_icd; // --icd
#define DECLARE(name) static PFN_##name name;
GLOBAL_FUNCTIONS(DECLARE)
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE

static const uint32_t EXTENT = 64;
static const uint32_t BYTES = EXTENT * EXTENT * 4;
static const uint64_t SECONDS_30 = 30000000000ull;
static const VkShaderStageFlags BOTH = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
static const VkImageUsageFlags USAGE =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
static const uint8_t CLEARED[4] = {10, 20, 30, 40};
// The rectangle before the shader moves it, in pixels: [LOW, HIGH) both ways.
static const int LOW = 2, HIGH = 9;

// ----------------------------------------------------------------- model --
struct Words { int n[8][4]; }; // 256ths

static void sums(const Words &w, int k[4])
{
    for (int c = 0; c < 4; ++c) {
        k[c] = 0;
        for (int i = 0; i < 8; ++i) k[c] += (i + 1) * w.n[i][c];
    }
}

// Small distinct values, adjusted in word 0 so that both distances are whole.
static Words pattern(int seed)
{
    Words w{};
    for (int i = 0; i < 8; ++i)
        for (int c = 0; c < 4; ++c) w.n[i][c] = 1 + (i * 3 + c * 5 + seed * (i + c + 1)) % 3;
    int k[4];
    sums(w, k);
    w.n[0][2] += (8 - (k[0] + k[2]) % 8) % 8;
    w.n[0][3] += (8 - (k[1] + k[3]) % 8) % 8;
    return w;
}

struct Image64 {
    std::vector<uint8_t> pixels = std::vector<uint8_t>(BYTES);
    Image64()
    {
        for (uint32_t p = 0; p < BYTES; ++p) pixels[p] = CLEARED[p % 4];
    }
    void draw(const Words &w)
    {
        int k[4];
        sums(w, k);
        NEED(!((k[0] + k[2]) % 8) && !((k[1] + k[3]) % 8));
        for (int c = 0; c < 4; ++c) NEED(k[c] >= 0 && k[c] <= 255);
        const int dx = (k[0] + k[2]) / 8, dy = (k[1] + k[3]) / 8;
        NEED(HIGH + dx <= int(EXTENT) && HIGH + dy <= int(EXTENT));
        for (int y = LOW + dy; y < HIGH + dy; ++y)
            for (int x = LOW + dx; x < HIGH + dx; ++x)
                for (int c = 0; c < 4; ++c) pixels[(y * EXTENT + x) * 4 + c] = uint8_t(k[c]);
    }
};

static void values(const Words &w, float out[32])
{
    for (int i = 0; i < 32; ++i) out[i] = w.n[i / 4][i % 4] / 256.0f;
}

// --------------------------------------------------------------- objects --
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
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    Buffer vertices, readback;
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

// Every limit and format feature the pipeline, the image and the push range use.
static void need_limits(Env &env)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    const VkPhysicalDeviceLimits &limits = properties.limits;
    NEED(limits.maxPushConstantsSize >= 128);
    NEED(limits.maxVertexInputAttributes >= 1 && limits.maxVertexInputBindings >= 1 &&
        limits.maxVertexInputBindingStride >= 16 && limits.maxVertexOutputComponents >= 4);
    NEED(limits.maxViewports >= 1 && EXTENT <= limits.maxViewportDimensions[0] &&
        EXTENT <= limits.maxViewportDimensions[1] && limits.viewportBoundsRange[0] <= 0 &&
        float(EXTENT) <= limits.viewportBoundsRange[1]);
    NEED(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1 &&
        limits.maxPerStageResources >= 1);
    NEED(EXTENT <= limits.maxImageDimension2D && EXTENT <= limits.maxFramebufferWidth &&
        EXTENT <= limits.maxFramebufferHeight && limits.maxFramebufferLayers >= 1 &&
        (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
        limits.maxMemoryAllocationCount >= 8);
    VkFormatProperties position{}, color{};
    vkGetPhysicalDeviceFormatProperties(env.physical, VK_FORMAT_R32G32B32A32_SFLOAT, &position);
    NEED(position.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    vkGetPhysicalDeviceFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM, &color);
    NEED(color.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkImageFormatProperties image{};
    OK(vkGetPhysicalDeviceImageFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, USAGE, 0, &image));
    NEED(EXTENT <= image.maxExtent.width && EXTENT <= image.maxExtent.height &&
        image.maxMipLevels >= 1 && image.maxArrayLayers >= 1 &&
        (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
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

static void create_target(Env &env)
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {EXTENT, EXTENT, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = USAGE;
    OK(vkCreateImage(env.device, &info, nullptr, &env.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(env.device, env.image, &requirements);
    env.image_memory = allocate(env, requirements);
    OK(vkBindImageMemory(env.device, env.image, env.image_memory, 0));
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = env.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = info.format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    OK(vkCreateImageView(env.device, &view, nullptr, &env.view));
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
    // The previous use is the copy of the submission before.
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
    OK(vkCreateRenderPass(env.device, &pass, nullptr, &env.pass));
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = env.pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &env.view;
    framebuffer.width = framebuffer.height = EXTENT;
    framebuffer.layers = 1;
    OK(vkCreateFramebuffer(env.device, &framebuffer, nullptr, &env.framebuffer));
}

static void create_pipeline(Env &env)
{
    // One range, all 128 bytes, read by both stages.
    const VkPushConstantRange range{BOTH, 0, 128};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    OK(vkCreatePipelineLayout(env.device, &layout, nullptr, &env.layout));
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto &stage : stages)
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = env.vertex;
    stages[0].pName = "move";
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
    const VkViewport viewport{0, 0, float(EXTENT), float(EXTENT), 0, 1};
    const VkRect2D scissor{{0, 0}, {EXTENT, EXTENT}};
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
    info.renderPass = env.pass;
    info.basePipelineIndex = -1;
    OK(vkCreateGraphicsPipelines(env.device, VK_NULL_HANDLE, 1, &info, nullptr, &env.pipeline));
}

static void create_device(Env &env)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = env.family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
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
    env.vertex = load_shader(env, "push-128-vertex.spv");
    env.fragment = load_shader(env, "push-128-fragment.spv");
    create_target(env);
    create_pipeline(env);
    // Two triangles covering [LOW, HIGH) pixels both ways, before the move.
    env.vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 96);
    const float a = LOW * 2.0f / EXTENT - 1, b = HIGH * 2.0f / EXTENT - 1;
    const float rectangle[6][4] = {{a, a, 0, 1}, {b, a, 0, 1}, {a, b, 0, 1},
        {a, b, 0, 1}, {b, a, 0, 1}, {b, b, 0, 1}};
    std::memcpy(env.vertices.data, rectangle, sizeof(rectangle));
    env.readback = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BYTES);
}

static void destroy_device(Env &env)
{
    for (Buffer *buffer : {&env.vertices, &env.readback}) {
        vkDestroyBuffer(env.device, buffer->buffer, nullptr);
        vkFreeMemory(env.device, buffer->memory, nullptr);
    }
    vkDestroyPipeline(env.device, env.pipeline, nullptr);
    vkDestroyPipelineLayout(env.device, env.layout, nullptr);
    vkDestroyFramebuffer(env.device, env.framebuffer, nullptr);
    vkDestroyRenderPass(env.device, env.pass, nullptr);
    vkDestroyImageView(env.device, env.view, nullptr);
    vkDestroyImage(env.device, env.image, nullptr);
    vkFreeMemory(env.device, env.image_memory, nullptr);
    vkDestroyShaderModule(env.device, env.vertex, nullptr);
    vkDestroyShaderModule(env.device, env.fragment, nullptr);
    vkDestroyFence(env.device, env.fence, nullptr);
    vkDestroyCommandPool(env.device, env.pool, nullptr);
    vkDestroyDevice(env.device, nullptr);
}

// One render pass around "draws", a copy to the readback buffer, and a wait for
// the fence. Returns the number of wrong pixels against "want".
static unsigned render(Env &env, const std::function<void(VkCommandBuffer)> &draws,
    const Image64 &want, const char *what, bool print)
{
    std::memset(env.readback.data, 0x5a, BYTES);
    VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_info.commandPool = env.pool;
    allocate_info.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(env.device, &allocate_info, &command));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    OK(vkBeginCommandBuffer(command, &begin));
    VkClearValue clear{};
    for (int c = 0; c < 4; ++c) clear.color.float32[c] = CLEARED[c] / 255.0f;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = env.pass;
    pass.framebuffer = env.framebuffer;
    pass.renderArea = {{0, 0}, {EXTENT, EXTENT}};
    pass.clearValueCount = 1;
    pass.pClearValues = &clear;
    vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    const VkDeviceSize offset = 0;
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, env.pipeline);
    vkCmdBindVertexBuffers(command, 0, 1, &env.vertices.buffer, &offset);
    draws(command);
    vkCmdEndRenderPass(command);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {EXTENT, EXTENT, 1};
    vkCmdCopyImageToBuffer(command, env.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        env.readback.buffer, 1, &region);
    const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
        1, &host, 0, nullptr, 0, nullptr);
    OK(vkEndCommandBuffer(command));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    OK(vkQueueSubmit(env.queue, 1, &submit, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    OK(vkResetFences(env.device, 1, &env.fence));
    unsigned wrong = 0;
    for (uint32_t p = 0; p < EXTENT * EXTENT; ++p)
        if (std::memcmp(env.readback.data + p * 4, &want.pixels[p * 4], 4) && !wrong++) {
            const uint8_t *got = env.readback.data + p * 4, *expected = &want.pixels[p * 4];
            std::printf("  %s first wrong pixel (%u,%u): got %u,%u,%u,%u want %u,%u,%u,%u\n", what,
                p % EXTENT, p / EXTENT, got[0], got[1], got[2], got[3], expected[0], expected[1],
                expected[2], expected[3]);
        }
    if (print || wrong) std::printf("  %s: %u wrong pixels\n", what, wrong);
    return wrong;
}

static void push(Env &env, VkCommandBuffer command, uint32_t offset, uint32_t size,
    const float *all)
{
    vkCmdPushConstants(command, env.layout, BOTH, offset, size, all + offset / 4);
}

static void draw(VkCommandBuffer command) { vkCmdDraw(command, 6, 1, 0, 0); }

// ---------------------------------------------------------------- groups --
static void run_limits(Env &env)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(env.physical, &properties);
    std::printf("  maxPushConstantsSize=%u\n", properties.limits.maxPushConstantsSize);
    EXPECT(properties.limits.maxPushConstantsSize == 128);
}

static void run_words(Env &env)
{
    const Words base = pattern(0);
    // The whole range at once, for two unlike patterns.
    for (int seed = 0; seed < 2; ++seed) {
        const Words words = pattern(seed);
        float data[32];
        values(words, data);
        Image64 want;
        want.draw(words);
        char what[40];
        std::snprintf(what, sizeof(what), "pattern %d, one push of 128 bytes", seed);
        EXPECT(!render(env, [&](VkCommandBuffer command) {
            push(env, command, 0, 128, data);
            draw(command);
        }, want, what, true));
    }
    // Each word on its own: raising word 4i + c by 8 raises channel c of S by
    // 8(i + 1) 256ths and moves the rectangle i + 1 pixels, so a stage that
    // missed the word would give another colour or place.
    unsigned wrong_images = 0;
    std::vector<std::vector<uint8_t>> seen;
    for (int word = 0; word < 32; ++word) {
        Words words = base;
        words.n[word / 4][word % 4] += 8;
        float data[32];
        values(words, data);
        Image64 want;
        want.draw(words);
        Image64 unchanged;
        unchanged.draw(base);
        NEED(want.pixels != unchanged.pixels);
        for (const auto &other : seen) NEED(other != want.pixels);
        seen.push_back(want.pixels);
        char what[32];
        std::snprintf(what, sizeof(what), "word %d raised", word);
        wrong_images += render(env, [&](VkCommandBuffer command) {
            push(env, command, 0, 128, data);
            draw(command);
        }, want, what, false) != 0;
    }
    std::printf("  32 single-word cases: %u wrong images\n", wrong_images);
    EXPECT(!wrong_images);
    const Words other = pattern(1);
    float data[32];
    values(other, data);
    Image64 want;
    want.draw(other);
    EXPECT(!render(env, [&](VkCommandBuffer command) {
        for (uint32_t word = 0; word < 32; ++word) push(env, command, 124 - word * 4, 4, data);
        draw(command);
    }, want, "32 pushes of 4 bytes, last word first", true));
    EXPECT(!render(env, [&](VkCommandBuffer command) {
        push(env, command, 64, 64, data);
        push(env, command, 0, 64, data);
        draw(command);
    }, want, "two pushes of 64 bytes, upper half first", true));
}

static void run_partial(Env &env)
{
    // Three draws; each later one sees only what was updated before it.
    const Words first = pattern(0);
    Words second = first;
    second.n[7][3] += 16; // byte 124: moves 16 pixels down, alpha + 128
    Words third = second;
    for (int c = 0; c < 4; ++c) third.n[4][c] += 8; // bytes 64..79: 10 pixels each way
    float a[32], b[32], c[32];
    values(first, a);
    values(second, b);
    values(third, c);
    Image64 want;
    want.draw(first);
    want.draw(second);
    want.draw(third);
    Image64 final_only;
    final_only.draw(third);
    NEED(want.pixels != final_only.pixels);
    EXPECT(!render(env, [&](VkCommandBuffer command) {
        push(env, command, 0, 128, a);
        draw(command);
        push(env, command, 124, 4, b);
        draw(command);
        push(env, command, 64, 16, c);
        draw(command);
    }, want, "three draws with updates of bytes 124-127 and 64-79", true));
    // The next command buffer starts again from a full push.
    Image64 alone;
    alone.draw(first);
    EXPECT(!render(env, [&](VkCommandBuffer command) {
        push(env, command, 0, 128, a);
        draw(command);
    }, alone, "a later command buffer", true));
}

// ------------------------------------------------------------------ setup --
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
            {1, {"limits", "words", "partial"}, true}, args))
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
        if (body == run_limits) {
            body(env);
        } else {
            need_limits(env);
            create_device(env);
            body(env);
            destroy_device(env);
        }
        vkDestroyInstance(env.instance, nullptr);
        ++groups;
        std::printf("%s group %s checks=%u failures=%u\n", failures == before ? "PASS" : "FAIL",
            name, checks - before_checks, failures - before);
    };
    group("limits", run_limits);
    group("words", run_words);
    group("partial", run_partial);
    NEED(groups);
    if (failures)
        std::printf("RESULT FAIL: %u groups, %u checks, %u failures\n", groups, checks, failures);
    else
        std::printf("RESULT PASS: %u groups, %u checks\n", groups, checks);
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
}
