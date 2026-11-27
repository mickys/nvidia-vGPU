/* MIT. Native Vulkan loader test for the WDDM SPIR-V graphics profile. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); exit(1); \
} } while (0)
#define VK(call) do { VkResult result = (call); fprintf(stderr, "%s VkResult=%d\n", #call, result); if (result != VK_SUCCESS) { \
    fprintf(stderr, "%s:%d: %s returned %d\n", __FILE__, __LINE__, #call, result); exit(1); \
} } while (0)

enum { WIDTH = 32, HEIGHT = 24, PIXEL_BYTES = WIDTH * HEIGHT * 4 };

static VkShaderModule shader(VkDevice device, const char *path)
{
    uint32_t code[4096];
    FILE *f = fopen(path, "rb");
    CHECK(f);
    size_t bytes = fread(code, 1, sizeof(code), f);
    CHECK(bytes && bytes % 4 == 0 && feof(f) && !ferror(f));
    CHECK(!fclose(f));
    VkShaderModule module;
    VK(vkCreateShaderModule(device, &(VkShaderModuleCreateInfo){
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = bytes, .pCode = code,
    }, NULL, &module));
    return module;
}

static VkDeviceMemory allocate(VkDevice device, VkPhysicalDevice physical,
    VkMemoryRequirements req, VkMemoryPropertyFlags flags)
{
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        if (!(req.memoryTypeBits & (1u << i)) ||
            (memory.memoryTypes[i].propertyFlags & flags) != flags) continue;
        VkDeviceMemory handle;
        VK(vkAllocateMemory(device, &(VkMemoryAllocateInfo){
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = req.size, .memoryTypeIndex = i,
        }, NULL, &handle));
        return handle;
    }
    CHECK(0 && "no suitable memory type");
    return VK_NULL_HANDLE;
}

static void pixel(const unsigned char *image, unsigned x, unsigned y,
    const unsigned char expected[4], int tolerance)
{
    const unsigned char *actual = image + (y * WIDTH + x) * 4;
    printf("pixel (%u,%u) = %u %u %u %u\n", x, y, actual[0], actual[1], actual[2], actual[3]);
    for (unsigned i = 0; i < 4; i++)
        CHECK(abs(actual[i] - expected[i]) <= tolerance);
}

static void check_pixels(const unsigned char *image)
{
    pixel(image, 18, 7, (const unsigned char[]){48,0,64,255}, 1);
    pixel(image, 7, 16, (const unsigned char[]){255,0,255,255}, 0);
    pixel(image, 24, 3, (const unsigned char[]){255,0,255,255}, 0);
    pixel(image, 25, 7, (const unsigned char[]){255,0,255,255}, 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    static const float vertices[][4] = {{-1,-1,0.5,1}, {1,-1,0.5,1}, {1,1,0.5,1}};
    VkInstance instance;
    VK(vkCreateInstance(&(VkInstanceCreateInfo){.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &(VkApplicationInfo){.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .apiVersion = VK_API_VERSION_1_0}}, NULL, &instance));
    VkPhysicalDevice physical;
    uint32_t count = 1;
    VK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties device_info;
    vkGetPhysicalDeviceProperties(physical, &device_info);
    CHECK(device_info.vendorID == 0x10de && device_info.deviceID == 0x26b1);
    printf("Vulkan device: %s\n", device_info.deviceName);
    const VkPhysicalDeviceLimits *limits = &device_info.limits;
    printf("Vertex outputs=%u fragment inputs=%u color outputs=%u combined outputs=%u layers=%u\n",
        limits->maxVertexOutputComponents, limits->maxFragmentInputComponents,
        limits->maxFragmentOutputAttachments, limits->maxFragmentCombinedOutputResources,
        limits->maxImageArrayLayers);
    CHECK(limits->maxImageDimension2D >= WIDTH && limits->maxImageArrayLayers == 1);
    CHECK(limits->maxFramebufferWidth == WIDTH && limits->maxFramebufferHeight == HEIGHT &&
        limits->maxFramebufferLayers == 1 && limits->maxColorAttachments == 1);
    CHECK(limits->framebufferColorSampleCounts == VK_SAMPLE_COUNT_1_BIT);
    CHECK(limits->maxViewports == 1 && limits->maxViewportDimensions[0] == WIDTH &&
        limits->maxViewportDimensions[1] == HEIGHT && limits->viewportBoundsRange[0] == 0 &&
        limits->viewportBoundsRange[1] == WIDTH);
    CHECK(limits->maxVertexInputAttributes == 1 && limits->maxVertexInputBindings == 1 &&
        limits->maxVertexInputAttributeOffset == 0 && limits->maxVertexInputBindingStride == sizeof(vertices[0]));
    CHECK(limits->maxVertexOutputComponents >= 8 && limits->maxFragmentInputComponents >= 4);
    CHECK(limits->maxFragmentOutputAttachments == 1 && limits->maxFragmentCombinedOutputResources == 1 &&
        limits->maxPerStageResources == 1);
    CHECK(limits->lineWidthRange[0] == 1 && limits->lineWidthRange[1] == 1 &&
        limits->lineWidthGranularity == 0);
    CHECK(limits->subPixelPrecisionBits >= 4 && limits->viewportSubPixelBits >= 4);
    CHECK(limits->maxMemoryAllocationCount >= 2 && limits->minMemoryMapAlignment == 64 &&
        limits->bufferImageGranularity == 1 && limits->nonCoherentAtomSize == 1 &&
        limits->discreteQueuePriorities == 1);
    CHECK(limits->optimalBufferCopyOffsetAlignment == 4 &&
        limits->optimalBufferCopyRowPitchAlignment == 4);
    CHECK(limits->maxBoundDescriptorSets == 0 && limits->maxPushConstantsSize == 0);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));
    CHECK(queues);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t family = 0;
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    CHECK(count == 1 && family == 0);
    CHECK(queues[family].queueFlags == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT) &&
        queues[family].queueCount == 1 && queues[family].timestampValidBits == 0);
    printf("Queue family=%u flags=0x%x\n", family, queues[family].queueFlags);
    free(queues);
    const float priority = 1;
    VkDevice device;
    VK(vkCreateDevice(physical, &(VkDeviceCreateInfo){
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &(VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority},
    }, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties format_info;
    vkGetPhysicalDeviceFormatProperties(physical, format, &format_info);
    CHECK(format_info.linearTilingFeatures ==
        (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) &&
        !format_info.optimalTilingFeatures && !format_info.bufferFeatures);
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &format_info);
    CHECK(format_info.bufferFeatures == VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT &&
        !format_info.linearTilingFeatures && !format_info.optimalTilingFeatures);
    VkImageFormatProperties image_info;
    VK(vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        0, &image_info));
    CHECK(image_info.maxExtent.width == WIDTH && image_info.maxExtent.height == HEIGHT &&
        image_info.maxExtent.depth == 1 && image_info.maxMipLevels == 1 && image_info.maxArrayLayers == 1 &&
        image_info.sampleCounts == VK_SAMPLE_COUNT_1_BIT && image_info.maxResourceSize == 8192);
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImage image;
    VK(vkCreateImage(device, &(VkImageCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .tiling = VK_IMAGE_TILING_LINEAR, .extent = {WIDTH, HEIGHT, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
        NULL, &image));
    VkMemoryRequirements req;
    VkMemoryRequirements image_req;
    vkGetImageMemoryRequirements(device, image, &image_req);
    VkBuffer buffer;
    VK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = PIXEL_BYTES,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT}, NULL, &buffer));
    vkGetBufferMemoryRequirements(device, buffer, &req);
    const VkDeviceSize buffer_offset = (image_req.size + req.alignment - 1) &
        ~(req.alignment - 1);
    CHECK(image_req.alignment == 4096 && req.alignment == 4096 &&
        image_req.size == image_info.maxResourceSize && buffer_offset % limits->bufferImageGranularity == 0);
    req.size += buffer_offset;
    req.memoryTypeBits &= image_req.memoryTypeBits;
    VkDeviceMemory shared_memory = allocate(device, physical, req,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    printf("Shared image offset=0 buffer offset=%llu\n", (unsigned long long)buffer_offset);
    VK(vkBindImageMemory(device, image, shared_memory, 0));
    VK(vkBindBufferMemory(device, buffer, shared_memory, buffer_offset));
    VkImageView view;
    VK(vkCreateImageView(device, &(VkImageViewCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = range},
        NULL, &view));
    void *mapped;
    VK(vkMapMemory(device, shared_memory, buffer_offset, VK_WHOLE_SIZE, 0, &mapped));
    VkBuffer vertex;
    VK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof(vertices), .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT}, NULL, &vertex));
    vkGetBufferMemoryRequirements(device, vertex, &req);
    VkDeviceMemory vertex_memory = allocate(device, physical, req,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkBindBufferMemory(device, vertex, vertex_memory, 0));
    void *vertex_data;
    VK(vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &vertex_data));
    CHECK(((uintptr_t)vertex_data % limits->minMemoryMapAlignment) == 0 &&
        (((uintptr_t)mapped - buffer_offset) % limits->minMemoryMapAlignment) == 0);
    memcpy(vertex_data, vertices, sizeof(vertices));
    vkUnmapMemory(device, vertex_memory);

    VkRenderPass pass, framebuffer_pass;
    const VkRenderPassCreateInfo pass_info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &(VkAttachmentDescription){
            .format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
        .subpassCount = 1, .pSubpasses = &(VkSubpassDescription){
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
            .pColorAttachments = &(VkAttachmentReference){0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}},
        .dependencyCount = 1, .pDependencies = &(VkSubpassDependency){
            .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
            .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT},
    };
    VK(vkCreateRenderPass(device, &pass_info, NULL, &pass));
    VK(vkCreateRenderPass(device, &pass_info, NULL, &framebuffer_pass));
    VkFramebuffer framebuffer;
    VK(vkCreateFramebuffer(device, &(VkFramebufferCreateInfo){
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = framebuffer_pass,
        .attachmentCount = 1, .pAttachments = &view, .width = WIDTH, .height = HEIGHT, .layers = 1,
    }, NULL, &framebuffer));
    vkDestroyRenderPass(device, framebuffer_pass, NULL);

    VkShaderModule vs = shader(device, "vertex.spv"), fs = shader(device, "fragment.spv");
    const VkPipelineShaderStageCreateInfo stages[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "copyPosition"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "shade"},
    };
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(device, &(VkPipelineLayoutCreateInfo){
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}, NULL, &layout));
    VkPipeline pipeline;
    VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &(VkGraphicsPipelineCreateInfo){
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .layout = layout,
        .renderPass = pass, .basePipelineIndex = -1,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &(VkPipelineVertexInputStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = 1, .vertexAttributeDescriptionCount = 1,
            .pVertexBindingDescriptions = &(VkVertexInputBindingDescription){0, 16, VK_VERTEX_INPUT_RATE_VERTEX},
            .pVertexAttributeDescriptions = &(VkVertexInputAttributeDescription){0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}},
        .pInputAssemblyState = &(VkPipelineInputAssemblyStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST},
        .pViewportState = &(VkPipelineViewportStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1, .pViewports = &(VkViewport){2,3,24,16,0,1},
            .scissorCount = 1, .pScissors = &(VkRect2D){{3,4},{22,14}}},
        .pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1},
        .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT},
        .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
            .pAttachments = &(VkPipelineColorBlendAttachmentState){.colorWriteMask = 15}},
    }, NULL, &pipeline));
    VkCommandPool pool;
    VK(vkCreateCommandPool(device, &(VkCommandPoolCreateInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family}, NULL, &pool));
    VkCommandBuffer cmd;
    VK(vkAllocateCommandBuffers(device, &(VkCommandBufferAllocateInfo){
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .commandBufferCount = 1}, &cmd));
    VK(vkBeginCommandBuffer(cmd, &(VkCommandBufferBeginInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}));
    vkCmdBeginRenderPass(cmd, &(VkRenderPassBeginInfo){.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = framebuffer, .renderArea = {{0,0},{WIDTH,HEIGHT}},
        .clearValueCount = 1, .pClearValues = &(VkClearValue){.color.float32 = {1,0,1,1}}},
        VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex, (const VkDeviceSize[]){0});
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1,
        &(VkBufferImageCopy){.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {WIDTH, HEIGHT, 1}});
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &(VkMemoryBarrier){.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT},
        0, NULL, 0, NULL);
    VK(vkEndCommandBuffer(cmd));
    VkFence fence;
    VK(vkCreateFence(device, &(VkFenceCreateInfo){.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, NULL, &fence));
    VK(vkQueueSubmit(queue, 1, &(VkSubmitInfo){.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd}, fence));
    VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(5000000000)));
    check_pixels(mapped);

    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, vs, NULL);
    vkUnmapMemory(device, shared_memory);
    vkDestroyBuffer(device, buffer, NULL);
    vkDestroyBuffer(device, vertex, NULL);
    vkFreeMemory(device, vertex_memory, NULL);
    vkDestroyFramebuffer(device, framebuffer, NULL);
    vkDestroyRenderPass(device, pass, NULL);
    vkDestroyImageView(device, view, NULL);
    vkDestroyImage(device, image, NULL);
    vkFreeMemory(device, shared_memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
