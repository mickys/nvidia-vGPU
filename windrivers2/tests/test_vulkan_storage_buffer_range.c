// SPDX-License-Identifier: MIT
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define INIT(type) {.sType = VK_STRUCTURE_TYPE_##type}
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "RANGE_FAIL line=%d %s\n", __LINE__, #expr); return 1; } } while (0)
#define VK(expr) do { VkResult result = (expr); if (result != VK_SUCCESS) { \
    fprintf(stderr, "RANGE_FAIL line=%d %s result=%d\n", __LINE__, #expr, result); return 1; } } while (0)
#define INST(name) ((PFN_vk##name)gipa(instance, "vk" #name))
#define DEV(name) ((PFN_vk##name)gdpa(device, "vk" #name))
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkInstance instance;
static VkDevice device;
static const uint32_t range_bytes = 128u << 20;
static const uint32_t sentinel = 0x81ac7b5eu;

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    HMODULE loader = LoadLibraryExA(argv[1], NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    CHECK(loader);
    FARPROC entry = GetProcAddress(loader, "vkGetInstanceProcAddr");
    CHECK(entry);
    memcpy(&gipa, &entry, sizeof(gipa));
    CHECK(INST(CreateInstance));
    const VkInstanceCreateInfo create = INIT(INSTANCE_CREATE_INFO);
    VK(INST(CreateInstance)(&create, NULL, &instance));
    uint32_t count = 1;
    VkPhysicalDevice physical;
    VK(INST(EnumeratePhysicalDevices)(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties properties;
    INST(GetPhysicalDeviceProperties)(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    CHECK(properties.limits.maxStorageBufferRange == range_bytes);
    uint32_t families = 1;
    VkQueueFamilyProperties queue_props;
    INST(GetPhysicalDeviceQueueFamilyProperties)(physical, &families, &queue_props);
    CHECK(families == 1 && (queue_props.queueFlags & VK_QUEUE_COMPUTE_BIT));
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = INIT(DEVICE_QUEUE_CREATE_INFO);
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo dev = INIT(DEVICE_CREATE_INFO);
    dev.queueCreateInfoCount = 1;
    dev.pQueueCreateInfos = &queue_info;
    VK(INST(CreateDevice)(physical, &dev, NULL, &device));
    gdpa = INST(GetDeviceProcAddr);
    CHECK(gdpa && DEV(CmdDispatch));
    VkQueue queue;
    DEV(GetDeviceQueue)(device, 0, 0, &queue);
    CHECK(queue);
    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo set_def = INIT(DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set_def.bindingCount = 1; set_def.pBindings = &binding;
    VkDescriptorSetLayout set_layout;
    VK(DEV(CreateDescriptorSetLayout)(device, &set_def, NULL, &set_layout));
    VkPipelineLayoutCreateInfo layout_def = INIT(PIPELINE_LAYOUT_CREATE_INFO);
    layout_def.setLayoutCount = 1; layout_def.pSetLayouts = &set_layout;
    VkPipelineLayout layout;
    VK(DEV(CreatePipelineLayout)(device, &layout_def, NULL, &layout));
    VkBufferCreateInfo buffer_info = INIT(BUFFER_CREATE_INFO);
    buffer_info.size = range_bytes; buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buffer;
    VK(DEV(CreateBuffer)(device, &buffer_info, NULL, &buffer));
    VkMemoryRequirements req;
    DEV(GetBufferMemoryRequirements)(device, buffer, &req);
    CHECK(req.size == range_bytes);
    VkPhysicalDeviceMemoryProperties mem;
    INST(GetPhysicalDeviceMemoryProperties)(physical, &mem);
    VkMemoryAllocateInfo allocate = INIT(MEMORY_ALLOCATE_INFO);
    allocate.allocationSize = req.size;
    const VkMemoryPropertyFlags coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (allocate.memoryTypeIndex < mem.memoryTypeCount &&
        (!(req.memoryTypeBits & (1u << allocate.memoryTypeIndex)) ||
            (mem.memoryTypes[allocate.memoryTypeIndex].propertyFlags & coherent) != coherent))
        ++allocate.memoryTypeIndex;
    CHECK(allocate.memoryTypeIndex < mem.memoryTypeCount);
    VkDeviceMemory memory;
    VK(DEV(AllocateMemory)(device, &allocate, NULL, &memory));
    VK(DEV(BindBufferMemory)(device, buffer, memory, 0));
    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pool_def = INIT(DESCRIPTOR_POOL_CREATE_INFO);
    pool_def.maxSets = pool_def.poolSizeCount = 1; pool_def.pPoolSizes = &pool_size;
    VkDescriptorPool pool;
    VK(DEV(CreateDescriptorPool)(device, &pool_def, NULL, &pool));
    VkDescriptorSetAllocateInfo set_alloc = INIT(DESCRIPTOR_SET_ALLOCATE_INFO);
    set_alloc.descriptorPool = pool; set_alloc.descriptorSetCount = 1; set_alloc.pSetLayouts = &set_layout;
    VkDescriptorSet set;
    VK(DEV(AllocateDescriptorSets)(device, &set_alloc, &set));
    VkDescriptorBufferInfo view = {buffer, 0, range_bytes};
    VkWriteDescriptorSet write = INIT(WRITE_DESCRIPTOR_SET);
    write.dstSet = set; write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; write.pBufferInfo = &view;
    DEV(UpdateDescriptorSets)(device, 1, &write, 0, NULL);
    VkCommandPoolCreateInfo pool_create = INIT(COMMAND_POOL_CREATE_INFO);
    VkCommandPool commands;
    VK(DEV(CreateCommandPool)(device, &pool_create, NULL, &commands));
    FILE *file = fopen("storage-range.spv", "rb");
    CHECK(file);
    uint32_t words[256];
    size_t bytes = fread(words, 1, sizeof(words), file);
    CHECK(bytes && bytes % 4 == 0 && feof(file));
    fclose(file);
    VkShaderModuleCreateInfo sm = INIT(SHADER_MODULE_CREATE_INFO);
    sm.pCode = words;
    sm.codeSize = bytes;
    VkShaderModule shader;
    VK(DEV(CreateShaderModule)(device, &sm, NULL, &shader));
    VkComputePipelineCreateInfo cp = INIT(COMPUTE_PIPELINE_CREATE_INFO);
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = shader;
    cp.stage.pName = "main";
    cp.layout = layout;
    cp.basePipelineIndex = -1;
    VkPipeline pipe;
    VK(DEV(CreateComputePipelines)(device, VK_NULL_HANDLE, 1, &cp, NULL, &pipe));
    void *mapping;
    VK(DEV(MapMemory)(device, memory, 0, range_bytes, 0, &mapping));
    const uint32_t count_words = range_bytes / sizeof(uint32_t);
    for (uint32_t i = 0; i < count_words; ++i)
        ((uint32_t *)mapping)[i] = sentinel;
    DEV(UnmapMemory)(device, memory);
    VkCommandBufferAllocateInfo cb_alloc = INIT(COMMAND_BUFFER_ALLOCATE_INFO);
    cb_alloc.commandPool = commands;
    cb_alloc.commandBufferCount = 1;
    VkCommandBuffer command;
    VK(DEV(AllocateCommandBuffers)(device, &cb_alloc, &command));
    const VkCommandBufferBeginInfo begin = INIT(COMMAND_BUFFER_BEGIN_INFO);
    VK(DEV(BeginCommandBuffer)(command, &begin));
    const VkMemoryBarrier upload = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
    };
    DEV(CmdPipelineBarrier)(command, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &upload, 0, NULL, 0, NULL);
    DEV(CmdBindPipeline)(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    DEV(CmdBindDescriptorSets)(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    DEV(CmdDispatch)(command, 1, 1, 1);
    const VkMemoryBarrier readback = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    DEV(CmdPipelineBarrier)(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &readback, 0, NULL, 0, NULL);
    VK(DEV(EndCommandBuffer)(command));
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &command,
    };
    const VkFenceCreateInfo fence_info = INIT(FENCE_CREATE_INFO);
    VkFence fence;
    VK(DEV(CreateFence)(device, &fence_info, NULL, &fence));
    VK(DEV(QueueSubmit)(queue, 1, &submit, fence));
    VK(DEV(WaitForFences)(device, 1, &fence, VK_TRUE, 30000000000ull));
    VK(DEV(MapMemory)(device, memory, 0, range_bytes, 0, &mapping));
    const uint32_t *actual = mapping;
    for (uint32_t i = 0; i < count_words; ++i) {
        const uint32_t expected = i == 0 ? 0x3e515926u :
            i == count_words - 1 ? 0x1067513cu : sentinel;
        if (actual[i] != expected) {
            fprintf(stderr, "word=%u expected=%08x actual=%08x\n", i, expected, actual[i]);
            return 1;
        }
    }
    DEV(UnmapMemory)(device, memory);
    DEV(DestroyFence)(device, fence, NULL);
    DEV(DestroyCommandPool)(device, commands, NULL);
    DEV(DestroyPipeline)(device, pipe, NULL);
    DEV(DestroyShaderModule)(device, shader, NULL);
    DEV(DestroyDescriptorPool)(device, pool, NULL);
    DEV(DestroyBuffer)(device, buffer, NULL);
    DEV(FreeMemory)(device, memory, NULL);
    DEV(DestroyPipelineLayout)(device, layout, NULL);
    DEV(DestroyDescriptorSetLayout)(device, set_layout, NULL);
    DEV(DestroyDevice)(device, NULL);
    INST(DestroyInstance)(instance, NULL);
    FreeLibrary(loader);
    printf("STORAGE_RANGE_READBACK=PASS bytes=%u words=%u\n", range_bytes, count_words);
    return 0;
}
