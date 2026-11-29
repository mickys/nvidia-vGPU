// SPDX-License-Identifier: MIT
// Offline only. It loads an ICD directly, without the loader, and calls vkCmdDispatchBase on a device
// that reports API 1.0. The ICD exposes that command before API 1.1 only in OSVGPU_WDDM_FIXTURE builds.
// Native credit needs a loader-selected run on an API 1.1 instance and device.
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define INIT(type) {.sType = VK_STRUCTURE_TYPE_##type}
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "BASE_FAIL line=%d %s\n", __LINE__, #expr); return 1; } } while (0)
#define VK(expr) do { VkResult result = (expr); if (result != VK_SUCCESS) { \
    fprintf(stderr, "BASE_FAIL line=%d %s result=%d\n", __LINE__, #expr, result); return 1; } } while (0)
#define INST(name) ((PFN_vk##name)gipa(instance, "vk" #name))
#define DEV(name) ((PFN_vk##name)gdpa(device, "vk" #name))
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkInstance instance;
static VkDevice device;
static const uint32_t sentinel = 0x81ac7b5eu;

static uint32_t index_of(uint32_t x, uint32_t y, uint32_t z)
{
    return x + 17 * y + 409 * z;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    HMODULE icd = LoadLibraryExA(argv[1], NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    CHECK(icd);
    FARPROC entry = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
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
    CHECK(gdpa && DEV(CmdDispatchBase));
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
    buffer_info.size = 4096; buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buffer;
    VK(DEV(CreateBuffer)(device, &buffer_info, NULL, &buffer));
    VkMemoryRequirements req;
    DEV(GetBufferMemoryRequirements)(device, buffer, &req);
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
    VkDescriptorBufferInfo view = {buffer, 0, 4096};
    VkWriteDescriptorSet write = INIT(WRITE_DESCRIPTOR_SET);
    write.dstSet = set; write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; write.pBufferInfo = &view;
    DEV(UpdateDescriptorSets)(device, 1, &write, 0, NULL);
    VkCommandPoolCreateInfo pool_create = INIT(COMMAND_POOL_CREATE_INFO);
    VkCommandPool commands;
    VK(DEV(CreateCommandPool)(device, &pool_create, NULL, &commands));
    for (unsigned v = 1; v <= 3; ++v) {
        char path[64];
        snprintf(path, sizeof(path), "dispatch-base-1%u.spv", v);
        FILE *file = fopen(path, "rb");
        CHECK(file);
        uint32_t words[4096];
        size_t bytes = fread(words, 1, sizeof(words), file);
        CHECK(bytes && bytes % 4 == 0 && feof(file));
        fclose(file);
        CHECK(words[1] == (0x00010000u | (v << 8)));
        VkShaderModuleCreateInfo sm = INIT(SHADER_MODULE_CREATE_INFO);
        sm.pCode = words; sm.codeSize = bytes;
        VkShaderModule shader;
        VK(DEV(CreateShaderModule)(device, &sm, NULL, &shader));
        VkComputePipelineCreateInfo cp = INIT(COMPUTE_PIPELINE_CREATE_INFO);
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cp.stage.module = shader; cp.stage.pName = "main";
        cp.layout = layout; cp.basePipelineIndex = -1; cp.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
        VkPipeline pipe;
        VK(DEV(CreateComputePipelines)(device, VK_NULL_HANDLE, 1, &cp, NULL, &pipe));
        DEV(DestroyShaderModule)(device, shader, NULL);
        for (unsigned based = 0; based < 2; ++based) {
            const uint32_t x0 = 2 * based, y0 = 3 * based, z0 = based;
            uint32_t expected[1024];
            for (unsigned i = 0; i < 1024; ++i) expected[i] = sentinel;
            expected[1] = 77; expected[2] = 901; expected[3] = 17423 + v;
            void *mapping;
            VK(DEV(MapMemory)(device, memory, 0, 4096, 0, &mapping));
            memcpy(mapping, expected, sizeof(expected));
            DEV(UnmapMemory)(device, memory);
            VkCommandBufferAllocateInfo cb_alloc = INIT(COMMAND_BUFFER_ALLOCATE_INFO);
            cb_alloc.commandPool = commands; cb_alloc.commandBufferCount = 1;
            VkCommandBuffer command;
            VK(DEV(AllocateCommandBuffers)(device, &cb_alloc, &command));
            const VkCommandBufferBeginInfo begin = INIT(COMMAND_BUFFER_BEGIN_INFO);
            VK(DEV(BeginCommandBuffer)(command, &begin));
            DEV(CmdBindPipeline)(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            DEV(CmdBindDescriptorSets)(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
            DEV(CmdDispatchBase)(command, x0, y0, z0, 2, 2, 2);
            VkMemoryBarrier barrier = INIT(MEMORY_BARRIER);
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            DEV(CmdPipelineBarrier)(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
            VK(DEV(EndCommandBuffer)(command));
            VkSubmitInfo submit = INIT(SUBMIT_INFO);
            submit.commandBufferCount = 1; submit.pCommandBuffers = &command;
            VK(DEV(QueueSubmit)(queue, 1, &submit, VK_NULL_HANDLE));
            VK(DEV(QueueWaitIdle)(queue));
            VK(DEV(MapMemory)(device, memory, 0, 4096, 0, &mapping));
            for (uint32_t z = z0; z < z0 + 2; ++z)
                for (uint32_t y = y0; y < y0 + 2; ++y)
                    for (uint32_t x = x0; x < x0 + 2; ++x) {
                        const uint32_t index = index_of(x, y, z);
                        expected[4 + index] = expected[3] + index;
                    }
            for (unsigned i = 0; i < 1024; ++i) {
                const uint32_t actual = ((const uint32_t *)mapping)[i];
                if (actual != expected[i]) {
                    fprintf(stderr, "SPIR-V 1.%u base=%u,%u,%u word=%u expected=%08x actual=%08x\n",
                        v, x0, y0, z0, i, expected[i], actual);
                    return 1;
                }
            }
            DEV(UnmapMemory)(device, memory);
            DEV(FreeCommandBuffers)(device, commands, 1, &command);
            printf("GENERAL_BASE_READBACK=PASS spv=1.%u base=%u,%u,%u bytes=4096\n", v, x0, y0, z0);
        }
        DEV(DestroyPipeline)(device, pipe, NULL);
    }
    DEV(DestroyCommandPool)(device, commands, NULL);
    DEV(DestroyDescriptorPool)(device, pool, NULL);
    DEV(DestroyBuffer)(device, buffer, NULL);
    DEV(FreeMemory)(device, memory, NULL);
    DEV(DestroyPipelineLayout)(device, layout, NULL);
    DEV(DestroyDescriptorSetLayout)(device, set_layout, NULL);
    DEV(DestroyDevice)(device, NULL);
    INST(DestroyInstance)(instance, NULL);
    FreeLibrary(icd);
    return 0;
}
