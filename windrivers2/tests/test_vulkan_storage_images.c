// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define INIT(type) {.sType = VK_STRUCTURE_TYPE_##type}
#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "STORAGE_IMAGE_FAILURE line=%d %s\n", __LINE__, #test); return 1; \
} } while (0)
#define VK(call) do { VkResult result = (call); if (result != VK_SUCCESS) { \
    fprintf(stderr, "STORAGE_IMAGE_FAILURE line=%d %s returned %d\n", __LINE__, #call, result); \
    return 1; \
} } while (0)

struct specimen {
    const char *name;
    VkFormat format;
    unsigned bytes;
    uint32_t pixel[4];
};

static const struct specimen cases[] = {
    {"Rgba8", VK_FORMAT_R8G8B8A8_UNORM, 4, {0x476a230f}},
    {"Rgba8Snorm", VK_FORMAT_R8G8B8A8_SNORM, 4, {0xff013282}},
    {"Rgba8ui", VK_FORMAT_R8G8B8A8_UINT, 4, {0xe768239a}},
    {"Rgba8i", VK_FORMAT_R8G8B8A8_SINT, 4, {0x6178c285}},
    {"Rgba16ui", VK_FORMAT_R16G16B16A16_UINT, 8, {0x81234567, 0x2345ea32}},
    {"Rgba16i", VK_FORMAT_R16G16B16A16_SINT, 8, {0x83456712, 0x2345ebcd}},
    {"Rgba16f", VK_FORMAT_R16G16B16A16_SFLOAT, 8, {0x3400bc00, 0x38004000}},
    {"R32ui", VK_FORMAT_R32_UINT, 4, {0x8adc0213}},
    {"R32i", VK_FORMAT_R32_SINT, 4, {0xadf07021}},
    {"R32f", VK_FORMAT_R32_SFLOAT, 4, {0xbe800000}},
    {"Rg32ui", VK_FORMAT_R32G32_UINT, 8, {0x8adc0213, 0x20304050}},
    {"Rg32i", VK_FORMAT_R32G32_SINT, 8, {0xadf07021, 0x20304050}},
    {"Rg32f", VK_FORMAT_R32G32_SFLOAT, 8, {0xbe800000, 0x3fa00000}},
    {"Rgba32ui", VK_FORMAT_R32G32B32A32_UINT, 16, {0x8adc0213, 0x20304050, 0xdbcf5132, 0x3f101121}},
    {"Rgba32i", VK_FORMAT_R32G32B32A32_SINT, 16, {0xadf07021, 0x20304050, 0x9a997777, 0x6def0579}},
    {"Rgba32f", VK_FORMAT_R32G32B32A32_SFLOAT, 16, {0xbe800000, 0x3fa00000, 0x3f000000, 0x40200000}},
};

enum { WIDTH = 8, HEIGHT = 4, PLANE_BYTES = 512, DATA_BYTES = 1536, ATOMIC_INVOCATIONS = 256 };
static const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

static uint32_t memory_type(const VkPhysicalDeviceMemoryProperties *memory, uint32_t bits,
    VkMemoryPropertyFlags flags)
{
    for (uint32_t i = 0; i < memory->memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory->memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    return UINT32_MAX;
}

static void image_barrier(VkCommandBuffer command, VkImage image, VkImageLayout old_layout,
    VkAccessFlags source, VkAccessFlags destination, VkPipelineStageFlags from, VkPipelineStageFlags to)
{
    VkImageMemoryBarrier barrier = INIT(IMAGE_MEMORY_BARRIER);
    barrier.oldLayout = old_layout;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcAccessMask = source;
    barrier.dstAccessMask = destination;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = range;
    vkCmdPipelineBarrier(command, from, to, 0, 0, NULL, 0, NULL, 1, &barrier);
}

static int run_case(const struct specimen *spec, VkPhysicalDevice physical, VkDevice device,
    uint32_t family, VkQueue queue, const VkPhysicalDeviceMemoryProperties *memory, bool atomics)
{
    printf("STORAGE_IMAGE_START %s\n", spec->name);
    fflush(stdout);
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    VkFormatProperties formats;
    vkGetPhysicalDeviceFormatProperties(physical, spec->format, &formats);
    CHECK(formats.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
    /* Only R32_UINT and R32_SINT may report storage-image atomics; --atomics-only requires them.
     * The default run covers every format and does not depend on the atomics switch. */
    const bool atomic_format = spec->format == VK_FORMAT_R32_UINT || spec->format == VK_FORMAT_R32_SINT;
    const bool atomic_bit = (formats.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT) != 0;
    CHECK(atomics ? atomic_bit : (atomic_format || !atomic_bit));
    VkImageFormatProperties properties;
    VK(vkGetPhysicalDeviceImageFormatProperties(physical, spec->format, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL, usage, 0, &properties));
    /* The created images are 2D, WIDTH x HEIGHT, one mip, one layer, one sample. */
    CHECK(properties.maxExtent.width >= WIDTH && properties.maxExtent.height >= HEIGHT &&
        properties.maxExtent.depth >= 1);
    CHECK(properties.maxMipLevels >= 1 && properties.maxArrayLayers >= 1);
    CHECK(properties.sampleCounts & VK_SAMPLE_COUNT_1_BIT);
    CHECK(properties.maxResourceSize >= (VkDeviceSize)WIDTH * HEIGHT * spec->bytes);

    VkImage images[2];
    VkImageView views[2];
    VkDeviceMemory image_memory[2];
    for (uint32_t i = 0; i < 2; ++i) {
        VkImageCreateInfo create = INIT(IMAGE_CREATE_INFO);
        create.imageType = VK_IMAGE_TYPE_2D;
        create.format = spec->format;
        create.extent = (VkExtent3D){WIDTH, HEIGHT, 1};
        create.mipLevels = create.arrayLayers = 1;
        create.samples = VK_SAMPLE_COUNT_1_BIT;
        create.tiling = VK_IMAGE_TILING_OPTIMAL;
        create.usage = usage;
        VK(vkCreateImage(device, &create, NULL, &images[i]));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device, images[i], &req);
        VkMemoryAllocateInfo allocate = INIT(MEMORY_ALLOCATE_INFO);
        allocate.allocationSize = req.size;
        allocate.memoryTypeIndex = memory_type(memory, req.memoryTypeBits, 0);
        CHECK(allocate.memoryTypeIndex != UINT32_MAX);
        VK(vkAllocateMemory(device, &allocate, NULL, &image_memory[i]));
        VK(vkBindImageMemory(device, images[i], image_memory[i], 0));
        VkImageViewCreateInfo view = INIT(IMAGE_VIEW_CREATE_INFO);
        view.image = images[i];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = spec->format;
        view.subresourceRange = range;
        VK(vkCreateImageView(device, &view, NULL, &views[i]));
    }
    VkBufferCreateInfo buffer_create = INIT(BUFFER_CREATE_INFO);
    buffer_create.size = DATA_BYTES;
    buffer_create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer data;
    VK(vkCreateBuffer(device, &buffer_create, NULL, &data));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, data, &req);
    VkMemoryAllocateInfo allocate = INIT(MEMORY_ALLOCATE_INFO);
    allocate.allocationSize = req.size;
    allocate.memoryTypeIndex = memory_type(memory, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(allocate.memoryTypeIndex != UINT32_MAX);
    VkDeviceMemory data_memory;
    VK(vkAllocateMemory(device, &allocate, NULL, &data_memory));
    VK(vkBindBufferMemory(device, data, data_memory, 0));
    void *mapping;
    VK(vkMapMemory(device, data_memory, 0, VK_WHOLE_SIZE, 0, &mapping));
    memset(mapping, 0x32, DATA_BYTES);
    memcpy((uint8_t *)mapping + spec->bytes, spec->pixel, spec->bytes);

    memset((uint8_t *)mapping + PLANE_BYTES, 0, PLANE_BYTES);
    const uint32_t initial = spec->format == VK_FORMAT_R32_SINT ? (uint32_t)-400 : 9;
    if (atomics)
        memcpy((uint8_t *)mapping + PLANE_BYTES + WIDTH * spec->bytes, &initial, sizeof(initial));
    vkUnmapMemory(device, data_memory);

    const VkDescriptorSetLayoutBinding entries[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo set_def = INIT(DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set_def.bindingCount = 2;
    set_def.pBindings = entries;
    VkDescriptorSetLayout set_layout;
    VK(vkCreateDescriptorSetLayout(device, &set_def, NULL, &set_layout));
    VkPipelineLayoutCreateInfo layout_def = INIT(PIPELINE_LAYOUT_CREATE_INFO);
    layout_def.setLayoutCount = 1;
    layout_def.pSetLayouts = &set_layout;
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(device, &layout_def, NULL, &layout));
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2};
    VkDescriptorPoolCreateInfo pool_def = INIT(DESCRIPTOR_POOL_CREATE_INFO);
    pool_def.maxSets = pool_def.poolSizeCount = 1;
    pool_def.pPoolSizes = &size;
    VkDescriptorPool pool;
    VK(vkCreateDescriptorPool(device, &pool_def, NULL, &pool));
    VkDescriptorSetAllocateInfo set_defn = INIT(DESCRIPTOR_SET_ALLOCATE_INFO);
    set_defn.descriptorPool = pool;
    set_defn.descriptorSetCount = 1;
    set_defn.pSetLayouts = &set_layout;
    VkDescriptorSet set;
    VK(vkAllocateDescriptorSets(device, &set_defn, &set));
    for (uint32_t i = 0; i < 2; ++i) {
        const VkDescriptorImageInfo info = {VK_NULL_HANDLE, views[i], VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write = INIT(WRITE_DESCRIPTOR_SET);
        write.dstSet = set;
        write.dstBinding = i;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    }

    char path[64];
    snprintf(path, sizeof(path), "%s-%s.spv", atomics ? "atomic" : "image", spec->name);
    FILE *file = fopen(path, "rb");
    CHECK(file);
    uint32_t code[4096];
    const size_t bytes = fread(code, 1, sizeof(code), file);
    CHECK(bytes && bytes % 4 == 0 && feof(file));
    fclose(file);
    VkShaderModuleCreateInfo shader_def = INIT(SHADER_MODULE_CREATE_INFO);
    shader_def.codeSize = bytes;
    shader_def.pCode = code;
    VkShaderModule shader;
    VK(vkCreateShaderModule(device, &shader_def, NULL, &shader));
    VkComputePipelineCreateInfo pipe_def = INIT(COMPUTE_PIPELINE_CREATE_INFO);
    pipe_def.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipe_def.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipe_def.stage.pName = "main";
    pipe_def.stage.module = shader;
    pipe_def.layout = layout;
    pipe_def.basePipelineIndex = -1;
    VkPipeline pipeline;
    VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipe_def, NULL, &pipeline));
    vkDestroyShaderModule(device, shader, NULL);

    VkCommandPoolCreateInfo command_pool_def = INIT(COMMAND_POOL_CREATE_INFO);
    command_pool_def.queueFamilyIndex = family;
    VkCommandPool command_pool;
    VK(vkCreateCommandPool(device, &command_pool_def, NULL, &command_pool));
    VkCommandBufferAllocateInfo cmd_def = INIT(COMMAND_BUFFER_ALLOCATE_INFO);
    cmd_def.commandPool = command_pool;
    cmd_def.commandBufferCount = 1;
    VkCommandBuffer command;
    VK(vkAllocateCommandBuffers(device, &cmd_def, &command));
    const VkCommandBufferBeginInfo begin = INIT(COMMAND_BUFFER_BEGIN_INFO);
    VK(vkBeginCommandBuffer(command, &begin));
    VkBufferImageCopy region = {
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {WIDTH, HEIGHT, 1},
    };
    for (unsigned i = 0; i < 2; ++i) {
        image_barrier(command, images[i], VK_IMAGE_LAYOUT_UNDEFINED, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        region.bufferOffset = i * PLANE_BYTES;
        vkCmdCopyBufferToImage(command, data, images[i], VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        image_barrier(command, images[i], VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            /* The atomic read-modify-write also reads the uploaded images[1]. */
            !i ? VK_ACCESS_SHADER_READ_BIT : atomics ?
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(command, atomics ? ATOMIC_INVOCATIONS : 1, 1, 1);
    image_barrier(command, images[1], VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    region.bufferOffset = 2 * PLANE_BYTES;
    vkCmdCopyImageToBuffer(command, images[1], VK_IMAGE_LAYOUT_GENERAL, data, 1, &region);
    VkMemoryBarrier memory_barrier = INIT(MEMORY_BARRIER);
    memory_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    memory_barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &memory_barrier, 0, NULL, 0, NULL);
    VK(vkEndCommandBuffer(command));
    VkSubmitInfo submit = INIT(SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    VK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VK(vkQueueWaitIdle(queue));
    VK(vkMapMemory(device, data_memory, 0, VK_WHOLE_SIZE, 0, &mapping));
    uint8_t expected[DATA_BYTES];
    memset(expected, 0x32, sizeof(expected));
    memcpy(expected + spec->bytes, spec->pixel, spec->bytes);
    memset(expected + PLANE_BYTES, 0, PLANE_BYTES);
    memset(expected + 2 * PLANE_BYTES, 0, WIDTH * HEIGHT * spec->bytes);
    uint8_t *written = expected + 2 * PLANE_BYTES + WIDTH * spec->bytes;
    if (atomics) {
        const uint32_t sum = initial + 3 * ATOMIC_INVOCATIONS;
        memcpy(expected + PLANE_BYTES + WIDTH * spec->bytes, &initial, sizeof(initial));
        memcpy(written, &sum, sizeof(sum));
    } else {
        memcpy(written, spec->pixel, spec->bytes);
    }
    for (unsigned i = 0; i < DATA_BYTES; ++i) {
        const uint8_t actual = ((const uint8_t *)mapping)[i];
        if (actual != expected[i]) {
            fprintf(stderr, "%s byte %u expected %02x actual %02x\n", spec->name, i, expected[i], actual);
            return 1;
        }
    }
    vkUnmapMemory(device, data_memory);
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyDescriptorPool(device, pool, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkDestroyBuffer(device, data, NULL);
    vkFreeMemory(device, data_memory, NULL);
    for (unsigned i = 0; i < 2; ++i) {
        vkDestroyImageView(device, views[i], NULL);
        vkDestroyImage(device, images[i], NULL);
        vkFreeMemory(device, image_memory[i], NULL);
    }
    if (atomics)
        printf("STORAGE_IMAGE_ATOMIC_READBACK=PASS %s invocations=%u bytes=%u value=%u\n",
            spec->name, ATOMIC_INVOCATIONS, DATA_BYTES, initial + 3 * ATOMIC_INVOCATIONS);
    else
        printf("STORAGE_IMAGE_READBACK=PASS %s bytes=%u\n", spec->name, DATA_BYTES);
    return 0;
}

int main(int argc, char **argv)
{
    const bool atomics = argc == 2 && !strcmp(argv[1], "--atomics-only");
    CHECK(argc == 1 || atomics);
    const VkInstanceCreateInfo create = INIT(INSTANCE_CREATE_INFO);
    VkInstance instance;
    VK(vkCreateInstance(&create, NULL, &instance));
    uint32_t count = 1;
    VkPhysicalDevice physical;
    VK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    CHECK(properties.limits.maxPerStageDescriptorStorageImages == 16);
    CHECK(properties.limits.maxDescriptorSetStorageImages == 16);
    /* Each case: one set, two storage images in the compute stage, three live allocations
     * (two images and the staging buffer), vkCmdDispatch(1, 1, 1) of a 1x1x1 workgroup. */
    CHECK(properties.limits.maxBoundDescriptorSets >= 1);
    CHECK(properties.limits.maxPerStageResources >= 2);
    CHECK(properties.limits.maxMemoryAllocationCount >= 3);
    for (unsigned axis = 0; axis < 3; ++axis)
        CHECK(properties.limits.maxComputeWorkGroupCount[axis] >= 1 &&
            properties.limits.maxComputeWorkGroupSize[axis] >= 1);
    CHECK(properties.limits.maxComputeWorkGroupInvocations >= 1);
    /* --atomics-only dispatches ATOMIC_INVOCATIONS x 1 x 1 workgroups. */
    CHECK(!atomics || properties.limits.maxComputeWorkGroupCount[0] >= ATOMIC_INVOCATIONS);
    uint32_t queues = 1;
    VkQueueFamilyProperties family;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &queues, &family);
    CHECK(queues == 1 && (family.queueFlags & VK_QUEUE_COMPUTE_BIT));
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_def = INIT(DEVICE_QUEUE_CREATE_INFO);
    queue_def.queueCount = 1;
    queue_def.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_def = INIT(DEVICE_CREATE_INFO);
    device_def.queueCreateInfoCount = 1;
    device_def.pQueueCreateInfos = &queue_def;
    VkDevice device;
    VK(vkCreateDevice(physical, &device_def, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);
    CHECK(queue);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const VkFormat format = cases[i].format;
        if (atomics && format != VK_FORMAT_R32_UINT && format != VK_FORMAT_R32_SINT) {
            VkFormatProperties format_properties;
            vkGetPhysicalDeviceFormatProperties(physical, format, &format_properties);
            /* Storage-image support for these formats depends on the separate storage-image switch. */
            CHECK(!(format_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT));
            continue;
        }
        if (run_case(&cases[i], physical, device, 0, queue, &memory, atomics)) return 1;
    }
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
