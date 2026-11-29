/* MIT. Native Vulkan loader test for the WDDM SPIR-V graphics profile. */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <windows.h>

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); exit(1); \
} } while (0)
#define VK(call) do { VkResult result = (call); fprintf(stderr, "%s VkResult=%d\n", #call, result); if (result != VK_SUCCESS) { \
    fprintf(stderr, "%s:%d: %s returned %d\n", __FILE__, __LINE__, #call, result); exit(1); \
} } while (0)

enum { MAX_DIMENSION = 1024 };
static unsigned width, height, x_origin, y_origin;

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

/* Every allocation of a scene stays live until the end, so the count of calls is
 * the count of live allocations. The scene gates exactly this many. */
static uint32_t scene_allocations, made_allocations;

static VkDeviceMemory allocate(VkDevice device, VkPhysicalDevice physical,
    VkMemoryRequirements req, VkMemoryPropertyFlags flags)
{
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        if (!(req.memoryTypeBits & (1u << i)) ||
            (memory.memoryTypes[i].propertyFlags & flags) != flags) continue;
        VkDeviceMemory handle;
        CHECK(++made_allocations <= scene_allocations);
        VK(vkAllocateMemory(device, &(VkMemoryAllocateInfo){
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = req.size, .memoryTypeIndex = i,
        }, NULL, &handle));
        return handle;
    }
    CHECK(0 && "no suitable memory type");
    return VK_NULL_HANDLE;
}

static int pixel_matches(const unsigned char actual[4], const unsigned char expected[4],
    int tolerance)
{
    for (unsigned i = 0; i < 4; ++i)
        if (abs(actual[i] - expected[i]) > tolerance) return 0;
    return 1;
}

static void pixel(const unsigned char *image, unsigned x, unsigned y,
    const unsigned char expected[4], int tolerance)
{
    const unsigned char *actual = image + (y * width + x) * 4;
    printf("pixel (%u,%u) = %u %u %u %u\n", x, y, actual[0], actual[1], actual[2], actual[3]);
    for (unsigned i = 0; i < 4; i++)
        CHECK(abs(actual[i] - expected[i]) <= tolerance);
}

static void check_pixels(const unsigned char *image, int dynamic)
{
    pixel(image, 0, 0, (const unsigned char[]){255,0,255,255}, 0);
    pixel(image, x_origin + 18, y_origin + 7, (const unsigned char[]){48,0,64,255}, 1);
    pixel(image, x_origin + 6, y_origin + 14, dynamic ?
        (const unsigned char[]){0,56,64,255} : (const unsigned char[]){255,0,255,255}, 1);
    pixel(image, x_origin + 7, y_origin + 16, (const unsigned char[]){255,0,255,255}, 0);
    pixel(image, x_origin + 24, y_origin + 3, (const unsigned char[]){255,0,255,255}, 0);
    pixel(image, x_origin + 25, y_origin + 7, (const unsigned char[]){255,0,255,255}, 0);
}

struct compute_store {
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkDescriptorPool pool;
    VkDescriptorSet set;
};

static struct compute_store make_compute(VkDevice device, VkBuffer vertex)
{
    struct compute_store store;
    const VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VK(vkCreateDescriptorSetLayout(device, &(VkDescriptorSetLayoutCreateInfo){
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding}, NULL, &store.set_layout));
    VK(vkCreatePipelineLayout(device, &(VkPipelineLayoutCreateInfo){
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &store.set_layout}, NULL, &store.layout));
    VkShaderModule cs = shader(device, "compute.spv");
    VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &(VkComputePipelineCreateInfo){
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = store.layout,
        .basePipelineIndex = -1, .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "writeResult"}},
        NULL, &store.pipeline));
    vkDestroyShaderModule(device, cs, NULL);
    const VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VK(vkCreateDescriptorPool(device, &(VkDescriptorPoolCreateInfo){
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
        .poolSizeCount = 1, .pPoolSizes = &pool_size}, NULL, &store.pool));
    VK(vkAllocateDescriptorSets(device, &(VkDescriptorSetAllocateInfo){
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = store.pool,
        .descriptorSetCount = 1, .pSetLayouts = &store.set_layout}, &store.set));
    vkUpdateDescriptorSets(device, 1, &(VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = store.set,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &(VkDescriptorBufferInfo){vertex, 36, 16}}, 0, NULL);
    return store;
}

static void dispatch_store(VkCommandBuffer command, const struct compute_store *store)
{
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, store->pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, store->layout,
        0, 1, &store->set, 0, NULL);
    vkCmdDispatch(command, 1, 1, 1);
}

static void compute_vertex_barrier(VkCommandBuffer command, VkBuffer vertex,
    VkBool32 compute_first)
{
    const VkPipelineStageFlags compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    const VkPipelineStageFlags input = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    const VkAccessFlags store = VK_ACCESS_SHADER_WRITE_BIT;
    const VkAccessFlags read = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    const VkBufferMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = compute_first ? store : read, .dstAccessMask = compute_first ? read : store,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = vertex,
        .offset = 0, .size = VK_WHOLE_SIZE};
    vkCmdPipelineBarrier(command, compute_first ? compute : input, compute_first ? input : compute,
        0, 0, NULL, 1, &barrier, 0, NULL);
}

static int has_extension(VkPhysicalDevice physical, const char *name)
{
    uint32_t count = 0;
    VkResult status = physical ?
        vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL) :
        vkEnumerateInstanceExtensionProperties(NULL, &count, NULL);
    CHECK(status == VK_SUCCESS && count);
    VkExtensionProperties *items = calloc(count, sizeof(*items));
    CHECK(items);
    status = physical ? vkEnumerateDeviceExtensionProperties(physical, NULL, &count, items) :
        vkEnumerateInstanceExtensionProperties(NULL, &count, items);
    CHECK(status == VK_SUCCESS);
    int found = 0;
    for (uint32_t i = 0; i < count; ++i)
        found |= !strcmp(name, items[i].extensionName);
    free(items);
    return found;
}

static uint32_t max3(uint32_t a, uint32_t b, uint32_t c)
{
    const uint32_t m = a > b ? a : b;
    return m > c ? m : c;
}

int main(int argc, char **argv)
{
    const VkBool32 compute_first = argc == 2 && !strcmp(argv[1], "--compute-first");
    const VkBool32 compute_last = argc == 2 && !strcmp(argv[1], "--compute-last");
    const VkBool32 mixed_compute = compute_first || compute_last;
    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(argc <= 2);
    const uint32_t first_instance = argc == 2 && !strcmp(argv[1], "indexed16-first-instance");
    const char *mode = argc == 2 ? argv[1] : "dynamic";
    const int draw_parameters = !strncmp(mode, "draw-parameters-", 16);
    const int parameter_multi = draw_parameters && strstr(mode, "-multi") != NULL;
    const int parameter_indirect = draw_parameters && strstr(mode, "-indirect") != NULL;
    const int parameter_indexed = draw_parameters && strstr(mode, "-indexed") != NULL;
    const uint32_t parameter_draw_count = parameter_multi || parameter_indirect ? 2 : 1;
    const int ids_high = !strcmp(mode, "instances-high");
    const int ids_reference = !strcmp(mode, "instances-high-reference");
    const int ids_only = ids_high || ids_reference;
    const int instance_zero = !strcmp(mode, "instances-zero-base") || ids_reference;
    const int depth_instancing = !strncmp(mode, "instances-depth", 15);
    const int depth_instance_read_only = !strcmp(mode, "instances-depth-read-only");
    const int depth_indexed_indirect = !strcmp(mode, "instances-depth-indexed-indirect");
    const int instance_indexed = parameter_indexed || !strcmp(mode, "instances-indexed") ||
        !strcmp(mode, "instances-indexed-indirect") || depth_indexed_indirect ||
        !strcmp(mode, "instances-depth-indexed");
    const int instance_indirect = parameter_indirect || !strcmp(mode, "instances-indirect") ||
        !strcmp(mode, "instances-indexed-indirect") || depth_indexed_indirect ||
        !strcmp(mode, "instances-depth-indirect");
    const int instancing = draw_parameters || !strncmp(mode, "instances-", 10);
    const uint32_t base_instance = ids_high ? (1u << 27) : instance_zero ? 0 : 1;
    const int indexed16 = instance_indexed || first_instance || (argc == 2 && !strcmp(argv[1], "indexed16"));
    const int shared_index = argc == 2 && !strcmp(argv[1], "shared-index");
    const int short_vertex = argc == 2 && !strcmp(argv[1], "short-vertex");
    const int indexed32 = shared_index || short_vertex ||
        (argc == 2 && !strcmp(argv[1], "indexed32"));
    const int indexed = indexed16 || indexed32;
    const int occlusion = !strcmp(mode, "occlusion");
    const int depth_far = !strcmp(mode, "depth-far");
    const int depth_near_first = !strcmp(mode, "depth-near-first");
    const int depth_far_first = !strcmp(mode, "depth-far-first");
    const int depth_read_only = !strcmp(mode, "depth-read-only");
    const int depth_clear_zero = !strcmp(mode, "depth-clear-zero");
    const int depth_combined = !strcmp(mode, "depth-combined");
    const int depth_uniform = !strcmp(mode, "depth-uniform");
    const int depth_push = !strcmp(mode, "depth-push");
    const int depth = depth_instancing || depth_push || depth_uniform || depth_far || depth_near_first || depth_far_first || depth_read_only ||
        depth_clear_zero || depth_combined;
    const int multipass = !strcmp(mode, "multipass");
    const int vertex_uniform = !strcmp(mode, "vertex-uniform");
    const int template_uniform = !strcmp(mode, "template-uniform");
    const int secondary_stale_push = !strcmp(mode, "secondary-stale-push");
    const int dual_push = !strcmp(mode, "dual-push");
    const int mixed_push = !strcmp(mode, "mixed-push");
    const int secondary_push = secondary_stale_push || mixed_push || !strcmp(mode, "secondary-repush");
    /* push-incomplete and secondary-stale-push draw without a complete push on
     * purpose and expect the driver to refuse the submission. That is invalid
     * usage (VUID-vkCmdDraw-None-08601): robustness checks, never native
     * evidence for a row. */
    const int push_incomplete = secondary_stale_push || !strcmp(mode, "push-incomplete");
    const int push_constants = depth_push || dual_push || secondary_push || push_incomplete || !strcmp(mode, "push-constants");
    const int uniform = depth_uniform || mixed_push || vertex_uniform || template_uniform || !strcmp(mode, "uniform");
    const int tiny_static = !strcmp(mode, "tiny-static");
    const int tiny_dynamic = !strcmp(mode, "tiny-dynamic");
    const int mixed_viewport = !strcmp(mode, "mixed-viewport") || !strcmp(mode, "stale-scissor");
    const int mixed_scissor = !strcmp(mode, "mixed-scissor") || !strcmp(mode, "stale-viewport");
    const int stale = !strncmp(mode, "stale-", 6);
    const int dynamic = instancing || occlusion || mixed_compute || argc == 1 || !strcmp(mode, "odd") || indexed ||
        depth || tiny_dynamic || mixed_viewport || mixed_scissor || multipass || uniform || push_constants;
    const int odd = argc == 2 && !strcmp(argv[1], "odd");
    CHECK(dynamic || tiny_static || !strcmp(mode, "static"));
    width = (depth || occlusion || instancing) ? 32 : odd ? 257 : MAX_DIMENSION;
    height = (depth || occlusion || instancing) ? 24 : odd ? 129 : MAX_DIMENSION;
    x_origin = width - 32;
    y_origin = height - 24;
    const unsigned pixel_bytes = width * height * 4;
    // Keep the query copy beyond the image readback's byte range.
    const VkDeviceSize query_offset = (pixel_bytes + 7u) & ~(VkDeviceSize)7u;
    const VkDeviceSize query_stride = 2 * sizeof(uint64_t);
    const VkDeviceSize depth_copy_offset = (pixel_bytes + 127u) & ~(VkDeviceSize)127u;
    const unsigned depth_row_texels = 64;
    const unsigned depth_copy_rows = height - 1;
    const VkDeviceSize depth_copy_bytes = depth_copy_rows * depth_row_texels * sizeof(uint16_t);
    const uint64_t query_sentinel = UINT64_C(0xfeedfacecafebeef);
    printf("Target extent %ux%u\n", width, height);
    float vertices[][4] = {
        {0,0,0,1}, {-1,-1,0.5,1}, {1,-1,0.5,1}, {1,1,0.5,1},
        {-0.75,0.25,0.5,1}, {-0.25,0.25,0.5,1}, {-0.75,0.75,0.5,1}};
    if (depth) {
        for (unsigned i = 1; i < 4; ++i) {
            vertices[i][2] = 0.25f;
            memcpy(vertices[i+3], vertices[i], sizeof(vertices[i]));
            vertices[i+3][2] = 0.75f;
        }
    }
    if (occlusion) {
        vertices[2][0] = 3;
        vertices[3][0] = -1;
        vertices[3][1] = 3;
    }
    VkViewport viewport = {x_origin+2,y_origin+3,24,16,0,1};
    if (tiny_static) viewport.width = FLT_TRUE_MIN;
    if (tiny_dynamic) viewport.height = FLT_TRUE_MIN;
    const VkRect2D scissor = {{x_origin+3,y_origin+4},{22,14}};
    /* For controls with a deliberately broken driver: OSVGPU_TEST_ICD names a
     * DLL the loader then uses alone (VK_LUNARG_direct_driver_loading). A
     * process that runs elevated ignores VK_DRIVER_FILES. */
    const char *test_icd = getenv("OSVGPU_TEST_ICD");
    VkDirectDriverLoadingInfoLUNARG test_driver = {
        .sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    const VkDirectDriverLoadingListLUNARG test_drivers = {
        .sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG,
        .mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG,
        .driverCount = 1, .pDrivers = &test_driver};
    const char *const test_extension = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
    if (test_icd) {
        const HMODULE module = LoadLibraryA(test_icd);
        CHECK(module);
        const FARPROC entry = GetProcAddress(module, "vk_icdGetInstanceProcAddr");
        CHECK(entry);
        memcpy(&test_driver.pfnGetInstanceProcAddr, &entry, sizeof(entry));
        printf("test ICD %s\n", test_icd);
    }
    const char *properties_extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    if (parameter_multi) CHECK(has_extension(VK_NULL_HANDLE, properties_extension));
    const char *instance_extensions[2];
    uint32_t instance_extension_count = 0;
    if (test_icd) instance_extensions[instance_extension_count++] = test_extension;
    if (parameter_multi) instance_extensions[instance_extension_count++] = properties_extension;
    VkInstance instance;
    VK(vkCreateInstance(&(VkInstanceCreateInfo){.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pNext = test_icd ? &test_drivers : NULL,
        .enabledExtensionCount = instance_extension_count,
        .ppEnabledExtensionNames = instance_extensions,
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
    if (indexed) CHECK(limits->maxDrawIndexedIndexValue == UINT32_C(0xffffff));
    printf("Vertex outputs=%u fragment inputs=%u color outputs=%u combined outputs=%u layers=%u\n",
        limits->maxVertexOutputComponents, limits->maxFragmentInputComponents,
        limits->maxFragmentOutputAttachments, limits->maxFragmentCombinedOutputResources,
        limits->maxImageArrayLayers);
    /* The scenes use one layer and one colour attachment; layered and
     * multiple-attachment profiles may report more. */
    CHECK(limits->maxImageDimension2D >= MAX_DIMENSION && limits->maxImageArrayLayers >= 1);
    /* The scenes use MAX_DIMENSION; the large-render profile reports more (4096). */
    CHECK(limits->maxFramebufferWidth >= MAX_DIMENSION && limits->maxFramebufferHeight >= MAX_DIMENSION &&
        limits->maxFramebufferLayers >= 1 && limits->maxColorAttachments >= 1);
    /* 1x is required; the 4x RGBA8 path may add VK_SAMPLE_COUNT_4_BIT, nothing else. */
    CHECK((limits->framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
        !(limits->framebufferColorSampleCounts & ~(VkSampleCountFlags)(VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT)));
    CHECK(limits->maxViewports == 1 && limits->maxViewportDimensions[0] >= MAX_DIMENSION &&
        limits->maxViewportDimensions[1] >= MAX_DIMENSION && limits->viewportBoundsRange[0] <= 0 &&
        limits->viewportBoundsRange[1] >= MAX_DIMENSION);
    CHECK(limits->maxVertexInputAttributes == 1 && limits->maxVertexInputBindings == 1 &&
        limits->maxVertexInputAttributeOffset == 0 && limits->maxVertexInputBindingStride == sizeof(vertices[0]));
    CHECK(limits->maxVertexOutputComponents == 68 && limits->maxFragmentInputComponents == 64);
    CHECK(limits->maxFragmentOutputAttachments >= 1 && limits->maxFragmentCombinedOutputResources >= 1 &&
        /* At least main's totals: with sampled images every per-stage limit and the
         * color attachments, otherwise the largest compute or graphics set. */
        limits->maxPerStageResources >= (limits->maxPerStageDescriptorSampledImages ?
            limits->maxPerStageDescriptorUniformBuffers + limits->maxPerStageDescriptorStorageBuffers +
            limits->maxPerStageDescriptorSampledImages + limits->maxColorAttachments :
            max3(limits->maxPerStageDescriptorStorageImages, limits->maxPerStageDescriptorStorageBuffers,
                limits->maxUniformBufferRange ? 2u : 1u)));
    CHECK(limits->lineWidthRange[0] == 1 && limits->lineWidthRange[1] == 1 &&
        limits->lineWidthGranularity == 0);
    CHECK(limits->subPixelPrecisionBits == 4 && limits->viewportSubPixelBits == 4);
    /* Colour image and readback share one allocation, and the vertices have one.
     * D16, a separate index buffer, an indirect argument buffer and the uniform
     * buffer add one each. */
    scene_allocations = 2u + (depth ? 1u : 0u) + (indexed && !shared_index ? 1u : 0u) +
        (instance_indirect ? 1u : 0u) + (uniform ? 1u : 0u);
    printf("scene allocations=%u maxMemoryAllocationCount=%u\n", scene_allocations,
        limits->maxMemoryAllocationCount);
    if (instance_indirect) {
        printf("Indirect draws required=%u supported=%u\n",
            (uint32_t)parameter_draw_count, limits->maxDrawIndirectCount);
        CHECK(limits->maxDrawIndirectCount >= parameter_draw_count);
    }
    CHECK(limits->maxMemoryAllocationCount >= scene_allocations && limits->minMemoryMapAlignment == 64 &&
        limits->bufferImageGranularity == 1 && limits->nonCoherentAtomSize == 1 &&
        limits->discreteQueuePriorities == 1);
    CHECK(limits->optimalBufferCopyOffsetAlignment == 4 &&
        limits->optimalBufferCopyRowPitchAlignment == 4);
    CHECK(limits->maxBoundDescriptorSets <= 1 && (!mixed_compute || limits->maxBoundDescriptorSets == 1));
    CHECK(limits->maxPushConstantsSize == (limits->maxUniformBufferRange ? 128u : 0u));
    /* The push ranges below end at byte 32. */
    if (push_constants) {
        printf("maxPushConstantsSize=%u\n", limits->maxPushConstantsSize);
        CHECK(limits->maxPushConstantsSize >= 32);
    }
    if (!mixed_compute)
        CHECK(limits->maxBoundDescriptorSets == (limits->maxUniformBufferRange ? 1u : 0u));
    if (uniform) CHECK(limits->maxUniformBufferRange == 65536 &&
        limits->minUniformBufferOffsetAlignment == 256 &&
        limits->maxPerStageDescriptorUniformBuffers == 1 &&
        limits->maxDescriptorSetUniformBuffers >= 1);
    if (mixed_compute) {
        const uint32_t local_x = limits->maxComputeWorkGroupInvocations;
        CHECK((local_x == 1 || local_x == 2) &&
            (limits->maxPerStageDescriptorStorageBuffers == 1 ||
                limits->maxPerStageDescriptorStorageBuffers == 4) &&
            limits->maxDescriptorSetStorageBuffers == limits->maxPerStageDescriptorStorageBuffers &&
            limits->maxStorageBufferRange >= 16 && limits->minStorageBufferOffsetAlignment == 4);
        for (unsigned axis = 0; axis < 3; ++axis)
            CHECK(limits->maxComputeWorkGroupCount[axis] == (local_x == 2 ? 4u : 65535u) &&
                limits->maxComputeWorkGroupSize[axis] == (axis == 0 ? local_x : 1u));
    }
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));
    CHECK(queues);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t family = 0;
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    CHECK(count == 1 && family == 0);
    /* OSVGPU_TEST_TIMESTAMPS: the miniport was built with Vulkan timestamps. */
    CHECK(queues[family].queueFlags == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT | (queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) &&
        queues[family].queueCount == 1 &&
        queues[family].timestampValidBits == (getenv("OSVGPU_TEST_TIMESTAMPS") ? 64u : 0u));
    printf("Queue family=%u flags=0x%x\n", family, queues[family].queueFlags);
    CHECK(!mixed_compute || (queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT));
    free(queues);
    const float priority = 1;
    const VkPhysicalDeviceFeatures enabled = {
        .drawIndirectFirstInstance = instance_indirect, .multiDrawIndirect = parameter_indirect};
    VkPhysicalDeviceMultiDrawFeaturesEXT multi_feature = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT};
    const char *parameter_extensions[] = {VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME,
        VK_EXT_MULTI_DRAW_EXTENSION_NAME};
    if (draw_parameters) {
        CHECK(device_info.apiVersion == VK_API_VERSION_1_0);
        CHECK(has_extension(physical, parameter_extensions[0]));
        CHECK(!parameter_multi || has_extension(physical, parameter_extensions[1]));
        CHECK(limits->maxViewportDimensions[0] >= 24 && limits->maxViewportDimensions[1] >= 16);
        CHECK(!parameter_indexed || limits->maxDrawIndexedIndexValue >= 4);
        if (parameter_multi) {
            PFN_vkGetPhysicalDeviceFeatures2KHR features2 = (PFN_vkGetPhysicalDeviceFeatures2KHR)
                vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2KHR");
            CHECK(features2);
            VkPhysicalDeviceFeatures2 features = {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                .pNext = &multi_feature};
            features2(physical, &features);
            CHECK(multi_feature.multiDraw);
            PFN_vkGetPhysicalDeviceProperties2KHR properties2 = (PFN_vkGetPhysicalDeviceProperties2KHR)
                vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR");
            CHECK(properties2);
            VkPhysicalDeviceMultiDrawPropertiesEXT multi_limits = {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                .pNext = &multi_limits};
            properties2(physical, &properties);
            CHECK(multi_limits.maxMultiDrawCount >= parameter_draw_count);
        }
    }
    if (instance_indirect) {
        VkPhysicalDeviceFeatures supported;
        vkGetPhysicalDeviceFeatures(physical, &supported);
        CHECK(supported.drawIndirectFirstInstance);
        CHECK(!parameter_indirect || supported.multiDrawIndirect);
    }
    VkDevice device;
    VK(vkCreateDevice(physical, &(VkDeviceCreateInfo){
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pEnabledFeatures = instance_indirect ? &enabled : NULL,
        .pNext = parameter_multi ? &multi_feature : NULL,
        .enabledExtensionCount = draw_parameters ? (unsigned)(1 + parameter_multi) : (unsigned)template_uniform,
        .ppEnabledExtensionNames = draw_parameters ? parameter_extensions : template_uniform ?
            (const char *const[]){VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME} : NULL,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &(VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority},
    }, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties format_info;
    vkGetPhysicalDeviceFormatProperties(physical, format, &format_info);
    /* A miniport with the output state profile also reports blending. Linear
     * RGBA8 is always a transfer destination, and blits come in both
     * directions or not at all. */
    const VkFormatFeatureFlags blits =
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    /* One with the sampled path samples linear RGBA8, nearest and linear. */
    const VkFormatFeatureFlags sampled = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    CHECK((format_info.linearTilingFeatures & sampled) == 0 ||
        (format_info.linearTilingFeatures & sampled) == sampled);
    CHECK((format_info.linearTilingFeatures & ~(VkFormatFeatureFlags)
            (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | blits | sampled)) ==
        (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
         VK_FORMAT_FEATURE_TRANSFER_DST_BIT));
    CHECK((format_info.linearTilingFeatures & blits) == 0 ||
        (format_info.linearTilingFeatures & blits) == blits);
    /* Optimal RGBA8 is absent, or it is the 4x colour path's attachment and
     * transfer source, nothing more. The sampled path also reads uniform
     * texel buffers, of both formats. */
    const VkFormatFeatureFlags optimal_color = format_info.optimalTilingFeatures;
    const VkFormatFeatureFlags texel = (format_info.linearTilingFeatures & sampled) ?
        VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT : 0;
    CHECK((!optimal_color || optimal_color ==
            (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) &&
        format_info.bufferFeatures == texel);
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &format_info);
    CHECK(format_info.bufferFeatures == (VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT | texel) &&
        !format_info.linearTilingFeatures && !format_info.optimalTilingFeatures);
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageFormatProperties image_info;
    VK(vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, usage, 0, &image_info));
    CHECK(image_info.maxExtent.width >= MAX_DIMENSION && image_info.maxExtent.height >= MAX_DIMENSION &&
        image_info.maxExtent.depth == 1 && image_info.maxMipLevels == 1 &&
        image_info.maxArrayLayers >= 1 && image_info.sampleCounts == VK_SAMPLE_COUNT_1_BIT &&
        image_info.maxResourceSize >= MAX_DIMENSION * MAX_DIMENSION * 4);
    if (!optimal_color) {
        CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, usage, 0, &image_info) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    } else {
        VK(vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, usage, 0, &image_info));
        CHECK(image_info.sampleCounts == (VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT));
    }
    CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, &image_info) ==
        VK_ERROR_FORMAT_NOT_SUPPORTED);
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImage image;
    VK(vkCreateImage(device, &(VkImageCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .tiling = VK_IMAGE_TILING_LINEAR, .extent = {width, height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
        NULL, &image));
    VkMemoryRequirements req;
    VkMemoryRequirements image_req;
    vkGetImageMemoryRequirements(device, image, &image_req);
    VkBuffer buffer;
    VK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = depth_instancing ? depth_copy_offset + depth_copy_bytes :
            occlusion ? query_offset + 4 * query_stride : pixel_bytes,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT}, NULL, &buffer));
    vkGetBufferMemoryRequirements(device, buffer, &req);
    const VkDeviceSize buffer_offset = (image_req.size + req.alignment - 1) &
        ~(req.alignment - 1);
    const VkDeviceSize image_pitch = (width * 4 + 255u) & ~255u;
    const VkDeviceSize expected_image_size = (image_pitch * height + 4095u) & ~(VkDeviceSize)4095u;
    CHECK(image_req.alignment == 4096 && req.alignment == 4096 &&
        image_req.size == expected_image_size && buffer_offset % limits->bufferImageGranularity == 0);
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
    VkImage depth_image = VK_NULL_HANDLE;
    VkImageView depth_view = VK_NULL_HANDLE;
    VkDeviceMemory depth_memory = VK_NULL_HANDLE;
    if (depth) {
        const VkImageUsageFlags depth_usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
            (depth_instancing ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
        /* 1x is required; a 4x D16 path may add VK_SAMPLE_COUNT_4_BIT, nothing else. */
        CHECK((limits->framebufferDepthSampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
            !(limits->framebufferDepthSampleCounts & ~(VkSampleCountFlags)(VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT)));
        vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_D16_UNORM, &format_info);
        /* The D16 clear path adds TRANSFER_DST and the readback path TRANSFER_SRC.
         * Depth instancing copies the image out, so it needs both. No other
         * optimal-tiling feature may be reported. */
        const VkFormatFeatureFlags depth_features = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
            (depth_instancing ? VK_FORMAT_FEATURE_TRANSFER_SRC_BIT : 0);
        printf("D16 optimal features=0x%x required=0x%x\n", format_info.optimalTilingFeatures, depth_features);
        CHECK((format_info.optimalTilingFeatures & depth_features) == depth_features &&
            !(format_info.optimalTilingFeatures & ~(VkFormatFeatureFlags)(
                VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) &&
            !format_info.linearTilingFeatures && !format_info.bufferFeatures);
        VK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_D16_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, depth_usage, 0, &image_info));
        CHECK(image_info.maxExtent.width == MAX_DIMENSION && image_info.maxExtent.height == MAX_DIMENSION &&
            image_info.maxMipLevels == 1 && image_info.maxArrayLayers >= 1 &&
            (image_info.sampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
            !(image_info.sampleCounts & ~(VkSampleCountFlags)(VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT)) &&
            image_info.maxResourceSize >= (UINT64_C(1) << 31));
        CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_D16_UNORM, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_LINEAR, depth_usage, 0, &image_info) == VK_ERROR_FORMAT_NOT_SUPPORTED);
        VK(vkCreateImage(device, &(VkImageCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D16_UNORM,
            .tiling = VK_IMAGE_TILING_OPTIMAL, .extent = {width, height + 1, 1},
            .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .usage = depth_usage},
            NULL, &depth_image));
        vkGetImageMemoryRequirements(device, depth_image, &req);
        CHECK(req.alignment == 4096 && req.size == 4096);
        depth_memory = allocate(device, physical, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VK(vkBindImageMemory(device, depth_image, depth_memory, 0));
        VkImageViewCreateInfo depth_view_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = depth_image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_D16_UNORM,
            .components = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
                VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A},
            .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
        VK(vkCreateImageView(device, &depth_view_info, NULL, &depth_view));
    }
    void *mapped;
    VK(vkMapMemory(device, shared_memory, buffer_offset, VK_WHOLE_SIZE, 0, &mapped));
    if (depth_instancing)
        memset((unsigned char *)mapped + depth_copy_offset, 0xa5, (size_t)depth_copy_bytes);
    uint64_t *copied_queries = NULL;
    if (occlusion) {
        copied_queries = (uint64_t *)((unsigned char *)mapped + query_offset);
        for (unsigned i = 0; i < 8; ++i) copied_queries[i] = query_sentinel;
        printf("Image readback [0,%u), query readback [%llu,%llu)\n", pixel_bytes,
            (unsigned long long)query_offset, (unsigned long long)(query_offset + 4 * query_stride));
    }
    const uint32_t indices32[] = {1, 1, 4, 2, 3, 7, 5, 6};
    VkBuffer vertex;
    VK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = short_vertex ? 15 : sizeof(vertices) + (shared_index ? sizeof(indices32) : 0),
        .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
            (shared_index ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : 0) |
            (mixed_compute ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0)}, NULL, &vertex));
    vkGetBufferMemoryRequirements(device, vertex, &req);
    VkDeviceMemory vertex_memory = allocate(device, physical, req,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkBindBufferMemory(device, vertex, vertex_memory, 0));
    void *vertex_data;
    VK(vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &vertex_data));
    CHECK(((uintptr_t)vertex_data % limits->minMemoryMapAlignment) == 0 &&
        (((uintptr_t)mapped - buffer_offset) % limits->minMemoryMapAlignment) == 0);
    const VkDeviceSize vertex_bytes = req.size;
    memset(vertex_data, 0xa5, (size_t)vertex_bytes);
    const float instance_data[][4] = {{0.60f, 0.75f, 0.50f, 1},
        {depth_instancing ? 0 : -0.08f, 0.50f, 0.25f, 1},
        {depth_instancing ? 0 : 0.16f, 0.25f, 0.75f, 1}};
    if (draw_parameters) memset(vertex_data, 0, sizeof(vertices));
    else if (ids_only) {
        for (unsigned i = 1; i <= 3; ++i)
            memcpy((float *)vertex_data + 4 * i, instance_data[0], sizeof(instance_data[0]));
    } else if (instancing) memcpy(vertex_data, instance_data, sizeof(instance_data));
    else memcpy(vertex_data, vertices, short_vertex ? 15 : sizeof(vertices));
    if (shared_index)
        memcpy((unsigned char *)vertex_data + sizeof(vertices), indices32, sizeof(indices32));
    vkUnmapMemory(device, vertex_memory);

    VkBuffer index = VK_NULL_HANDLE;
    VkDeviceMemory index_memory = VK_NULL_HANDLE;
    const uint16_t indices16[] = {0, 0, 2, 0, 1, 5, 3, 4};
    const uint16_t instance_indices[] = {0, 0, 2, 3, 4, 0, 0, 0};
    if (shared_index) index = vertex;
    else if (indexed) {
        const size_t bytes = indexed16 ? sizeof(indices16) : sizeof(indices32);
        VK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = bytes, .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT}, NULL, &index));
        vkGetBufferMemoryRequirements(device, index, &req);
        index_memory = allocate(device, physical, req,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK(vkBindBufferMemory(device, index, index_memory, 0));
        void *data;
        VK(vkMapMemory(device, index_memory, 0, VK_WHOLE_SIZE, 0, &data));
        memcpy(data, instance_indexed ? (const void *)instance_indices :
            indexed16 ? (const void *)indices16 : (const void *)indices32, bytes);
        vkUnmapMemory(device, index_memory);
    }

    VkBuffer indirect = VK_NULL_HANDLE;
    VkDeviceMemory indirect_memory = VK_NULL_HANDLE;
    if (instance_indirect) {
        const VkDrawIndirectCommand ordinary[] = {
            {3, parameter_indirect ? 1u : 2u, 1, base_instance}, {3, 1, 1, 2}};
        const VkDrawIndexedIndirectCommand indexed_args[] = {
            {3, parameter_indirect ? 1u : 2u, 1, -1, base_instance}, {3, 1, 1, -1, 2}};
        const size_t bytes = parameter_draw_count *
            (indexed ? sizeof(indexed_args[0]) : sizeof(ordinary[0]));
        VK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = bytes, .usage = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT}, NULL, &indirect));
        vkGetBufferMemoryRequirements(device, indirect, &req);
        indirect_memory = allocate(device, physical, req,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK(vkBindBufferMemory(device, indirect, indirect_memory, 0));
        void *args;
        VK(vkMapMemory(device, indirect_memory, 0, VK_WHOLE_SIZE, 0, &args));
        memcpy(args, indexed ? (const void *)&indexed_args : (const void *)&ordinary, bytes);
        vkUnmapMemory(device, indirect_memory);
    }
    VkRenderPass pass, framebuffer_pass;
    const VkSubpassDependency pass_dependencies[] = {
        {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT},
        {.srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT},
    };
    const VkAttachmentDescription pass_attachments[] = {
        {.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
        {.format = VK_FORMAT_D16_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
    };
    const VkRenderPassCreateInfo pass_info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = depth ? 2 : 1, .pAttachments = pass_attachments,
        .subpassCount = 1, .pSubpasses = &(VkSubpassDescription){
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
            .pColorAttachments = &(VkAttachmentReference){0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
            .pDepthStencilAttachment = depth ?
                &(VkAttachmentReference){1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL} : NULL},
        .dependencyCount = multipass ? 2 : 1, .pDependencies = pass_dependencies,
    };
    VK(vkCreateRenderPass(device, &pass_info, NULL, &pass));
    VK(vkCreateRenderPass(device, &pass_info, NULL, &framebuffer_pass));
    VkFramebuffer framebuffer;
    VK(vkCreateFramebuffer(device, &(VkFramebufferCreateInfo){
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = framebuffer_pass,
        .attachmentCount = pass_info.attachmentCount, .pAttachments = (VkImageView[]){view, depth_view},
        .width = width, .height = depth ? height - 1 : height, .layers = 1,
    }, NULL, &framebuffer));
    vkDestroyRenderPass(device, framebuffer_pass, NULL);

    VkRenderPass load_pass = VK_NULL_HANDLE;
    if (multipass) {
        VkAttachmentDescription attachment = *pass_info.pAttachments;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        attachment.initialLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkRenderPassCreateInfo load_info = pass_info;
        load_info.pAttachments = &attachment;
        VK(vkCreateRenderPass(device, &load_info, NULL, &load_pass));
    }

    VkBuffer uniform_buffer = VK_NULL_HANDLE;
    VkDeviceMemory uniform_memory = VK_NULL_HANDLE;
    VkDescriptorSetLayout uniform_layout = VK_NULL_HANDLE;
    VkDescriptorPool uniform_pool = VK_NULL_HANDLE;
    VkDescriptorSet uniform_set = VK_NULL_HANDLE;
    if (uniform) {
        VK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = 272, .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT}, NULL, &uniform_buffer));
        vkGetBufferMemoryRequirements(device, uniform_buffer, &req);
        uniform_memory = allocate(device, physical, req,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK(vkBindBufferMemory(device, uniform_buffer, uniform_memory, 0));
        void *data;
        VK(vkMapMemory(device, uniform_memory, 0, VK_WHOLE_SIZE, 0, &data));
        memcpy(data, (const float[]){1,0,0,1}, 16);
        memcpy((unsigned char *)data + 256, (const float[]){0,1,0,1}, 16);
        vkUnmapMemory(device, uniform_memory);
        VK(vkCreateDescriptorSetLayout(device, &(VkDescriptorSetLayoutCreateInfo){
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1,
            .pBindings = &(VkDescriptorSetLayoutBinding){0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                1, vertex_uniform ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT,
                NULL}}, NULL, &uniform_layout));
        VK(vkCreateDescriptorPool(device, &(VkDescriptorPoolCreateInfo){
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1,
            .pPoolSizes = &(VkDescriptorPoolSize){VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}}, NULL, &uniform_pool));
        VK(vkAllocateDescriptorSets(device, &(VkDescriptorSetAllocateInfo){
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = uniform_pool,
            .descriptorSetCount = 1, .pSetLayouts = &uniform_layout}, &uniform_set));
        const VkDescriptorBufferInfo descriptor = {uniform_buffer, 256, 16};
        if (template_uniform) {
            const char *const names[] = {"vkCreateDescriptorUpdateTemplateKHR",
                "vkUpdateDescriptorSetWithTemplateKHR", "vkDestroyDescriptorUpdateTemplateKHR"};
            for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
                CHECK(vkGetInstanceProcAddr(instance, names[i]));
                CHECK(vkGetDeviceProcAddr(device, names[i]));
            }
            PFN_vkCreateDescriptorUpdateTemplateKHR create_template =
                (PFN_vkCreateDescriptorUpdateTemplateKHR)vkGetDeviceProcAddr(device, names[0]);
            PFN_vkUpdateDescriptorSetWithTemplateKHR update_template =
                (PFN_vkUpdateDescriptorSetWithTemplateKHR)vkGetDeviceProcAddr(device, names[1]);
            PFN_vkDestroyDescriptorUpdateTemplateKHR destroy_template =
                (PFN_vkDestroyDescriptorUpdateTemplateKHR)vkGetDeviceProcAddr(device, names[2]);
            VkDescriptorUpdateTemplate update;
            const VkDescriptorBufferInfo payload[] = {{uniform_buffer, 0, 16}, descriptor};
            const VkDescriptorUpdateTemplateEntry entry = {
                .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .offset = sizeof(payload[0]), .stride = sizeof(payload[0])};
            VK(create_template(device, &(VkDescriptorUpdateTemplateCreateInfo){
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,
                .descriptorUpdateEntryCount = 1, .pDescriptorUpdateEntries = &entry,
                .templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET,
                .descriptorSetLayout = uniform_layout}, NULL, &update));
            update_template(device, uniform_set, update, payload);
            destroy_template(device, update, NULL);
        } else {
            vkUpdateDescriptorSets(device, 1, &(VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uniform_set,
                .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .pBufferInfo = &descriptor}, 0, NULL);
        }
    }
    VkShaderModule vs = shader(device, draw_parameters ? "draw-parameters-vertex.spv" : depth_instancing ? "instance-depth-vertex.spv" : ids_high ? "instance-vertex-high.spv" :
        instancing ? "instance-vertex.spv" : (dual_push || mixed_push) ? "push-constant-vertex.spv" :
        vertex_uniform ? "uniform-vertex.spv" : "vertex.spv");
    VkShaderModule fs = shader(device, depth_uniform || mixed_push ? "uniform-combine.spv" :
        dual_push ? "push-constant-combine.spv" :
        (vertex_uniform || instancing) ? "varying-color.spv" :
        uniform ? "uniform.spv" : push_constants ? "push-constant.spv" : "fragment.spv");
    const VkPipelineShaderStageCreateInfo stages[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "copyPosition"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "shade"},
    };
    const VkPushConstantRange push_ranges[] = {
        {VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16},
        {VK_SHADER_STAGE_VERTEX_BIT, 0, 16}
    };
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(device, &(VkPipelineLayoutCreateInfo){
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = uniform,
        .pSetLayouts = uniform ? &uniform_layout : NULL,
        .pushConstantRangeCount = (dual_push || mixed_push) ? 2 : push_constants,
        .pPushConstantRanges = push_constants ? push_ranges : NULL}, NULL, &layout));
    VkPipeline pipeline;
    VkGraphicsPipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .layout = layout,
        .renderPass = pass, .basePipelineIndex = -1,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &(VkPipelineVertexInputStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = 1, .vertexAttributeDescriptionCount = 1,
            .pVertexBindingDescriptions = &(VkVertexInputBindingDescription){0, 16,
                instancing && !ids_only ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX},
            .pVertexAttributeDescriptions = &(VkVertexInputAttributeDescription){0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}},
        .pInputAssemblyState = &(VkPipelineInputAssemblyStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST},
        .pViewportState = &(VkPipelineViewportStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1, .pViewports = dynamic ? NULL : &viewport,
            .scissorCount = 1, .pScissors = dynamic ? NULL : &scissor},
        .pDynamicState = dynamic ? &(VkPipelineDynamicStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = (const VkDynamicState[]){VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}} : NULL,
        .pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1},
        .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT},
        .pDepthStencilState = &(VkPipelineDepthStencilStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable = depth, .depthWriteEnable = depth && !depth_read_only && !depth_instance_read_only,
            .depthCompareOp = VK_COMPARE_OP_LESS},
        .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
            .pAttachments = &(VkPipelineColorBlendAttachmentState){.colorWriteMask = 15}},
    };
    VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline));
    VkPipeline second = VK_NULL_HANDLE;
    if (multipass) {
        VkGraphicsPipelineCreateInfo second_info = pipeline_info;
        second_info.renderPass = load_pass;
        second_info.pDynamicState = NULL;
        VkPipelineViewportStateCreateInfo static_viewport = *pipeline_info.pViewportState;
        static_viewport.pViewports = &viewport;
        static_viewport.pScissors = &scissor;
        second_info.pViewportState = &static_viewport;
        VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &second_info, NULL, &second));
    }
    VkPipeline mixed = VK_NULL_HANDLE;
    if (mixed_viewport || mixed_scissor) {
        VkPipelineViewportStateCreateInfo viewport_state = *pipeline_info.pViewportState;
        viewport_state.pViewports = mixed_viewport ? NULL : &viewport;
        viewport_state.pScissors = mixed_scissor ? NULL : &scissor;
        const VkDynamicState component = mixed_viewport ? VK_DYNAMIC_STATE_VIEWPORT : VK_DYNAMIC_STATE_SCISSOR;
        pipeline_info.pViewportState = &viewport_state;
        pipeline_info.pDynamicState = &(VkPipelineDynamicStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 1, .pDynamicStates = &component};
        VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &mixed));
    }
    struct compute_store store = {0};
    if (mixed_compute) store = make_compute(device, vertex);

    VkCommandPool pool;
    VK(vkCreateCommandPool(device, &(VkCommandPoolCreateInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family}, NULL, &pool));
    VkCommandBuffer cmd;
    VK(vkAllocateCommandBuffers(device, &(VkCommandBufferAllocateInfo){
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .commandBufferCount = 1}, &cmd));
    VkCommandBuffer secondary = VK_NULL_HANDLE;
    if (secondary_push) {
        VK(vkAllocateCommandBuffers(device, &(VkCommandBufferAllocateInfo){
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
            .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = 1}, &secondary));
        VK(vkBeginCommandBuffer(secondary, &(VkCommandBufferBeginInfo){
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pInheritanceInfo = &(VkCommandBufferInheritanceInfo){
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO}}));
        VK(vkEndCommandBuffer(secondary));
    }
    VK(vkBeginCommandBuffer(cmd, &(VkCommandBufferBeginInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}));
    if (secondary_push) {
        const float stale_color[] = {1,0,0,1};
        if (mixed_push)
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, stale_color);
        else
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16, stale_color);
        vkCmdExecuteCommands(cmd, 1, &secondary);
    }
    if (compute_first) {
        dispatch_store(cmd, &store);
        compute_vertex_barrier(cmd, vertex, VK_TRUE);
    }
    if (depth) {
        const VkImageMemoryBarrier transition = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = depth_image,
            .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, NULL, 0, NULL, 1, &transition);
    }
    VkQueryPool occlusion_pool = VK_NULL_HANDLE;
    if (occlusion) {
        VK(vkCreateQueryPool(device, &(VkQueryPoolCreateInfo){
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = 4}, NULL, &occlusion_pool));
        vkCmdResetQueryPool(cmd, occlusion_pool, 0, 4);
    }
    vkCmdBeginRenderPass(cmd, &(VkRenderPassBeginInfo){.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = framebuffer,
        .renderArea = depth_instancing ? (VkRect2D){{0,0},{width,depth_copy_rows}} :
            depth ? (VkRect2D){{1,1},{width-2,height-3}} : (VkRect2D){{0,0},{width,height}},
        .clearValueCount = depth ? 2 : 1, .pClearValues = (VkClearValue[]){
            {.color.float32 = {1,0,1,1}}, {.depthStencil = {depth_clear_zero || depth_read_only ? 0.0f : 1.0f, 0}}}},
        VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex, (const VkDeviceSize[]){0});
    if (dynamic) {
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
    }
    if (mixed) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mixed);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    if (uniform) {
        CHECK(vkGetInstanceProcAddr(instance, "vkCmdBindDescriptorSets"));
        PFN_vkCmdBindDescriptorSets bind_set = (PFN_vkCmdBindDescriptorSets)
            vkGetDeviceProcAddr(device, "vkCmdBindDescriptorSets");
        CHECK(bind_set);
        bind_set(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &uniform_set, 0, NULL);
    }
    if (!stale && mixed_viewport) vkCmdSetScissor(cmd, 0, 1, &scissor);
    if (!stale && mixed_scissor) vkCmdSetViewport(cmd, 0, 1, &viewport);
    if (indexed) {
        const unsigned element = indexed16 ? 2 : 4;
        const int32_t base = indexed16 && !instance_indexed ? 1 : -1;
        CHECK(vkGetInstanceProcAddr(instance, "vkCmdBindIndexBuffer") &&
            vkGetInstanceProcAddr(instance, "vkCmdDrawIndexed"));
        PFN_vkCmdBindIndexBuffer bind_index = (PFN_vkCmdBindIndexBuffer)
            vkGetDeviceProcAddr(device, "vkCmdBindIndexBuffer");
        PFN_vkCmdDrawIndexed draw_indexed = (PFN_vkCmdDrawIndexed)
            vkGetDeviceProcAddr(device, "vkCmdDrawIndexed");
        CHECK(bind_index && draw_indexed);
        const VkDeviceSize index_offset = element + (shared_index ? sizeof(vertices) : 0);
        printf("draw indexBits=%u indexCount=%u instanceCount=%u bindOffset=%llu firstIndex=1 "
            "vertexOffset=%d firstInstance=%u indirect=%d shared=%d\n", element * 8,
            instance_indexed ? 3u : 6u, instance_indexed ? 2u : 1u,
            (unsigned long long)index_offset, base, instance_indexed ? base_instance : first_instance,
            instance_indirect, shared_index);
        bind_index(cmd, index, index_offset, indexed16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
        if (instance_indexed) {
            if (parameter_multi) {
                PFN_vkCmdDrawMultiIndexedEXT draw_multi_indexed = (PFN_vkCmdDrawMultiIndexedEXT)
                    vkGetDeviceProcAddr(device, "vkCmdDrawMultiIndexedEXT");
                CHECK(draw_multi_indexed);
                const VkMultiDrawIndexedInfoEXT draws[] = {{1, 3, -1}, {1, 3, -1}};
                draw_multi_indexed(cmd, 2, draws, 1, base_instance, sizeof(draws[0]), NULL);
            } else if (instance_indirect)
                vkCmdDrawIndexedIndirect(cmd, indirect, 0, parameter_draw_count, sizeof(VkDrawIndexedIndirectCommand));
            else draw_indexed(cmd, 3, draw_parameters ? 1 : 2, 1, base, base_instance);
        } else {
            draw_indexed(cmd, 6, 1, 1, base, first_instance);
            draw_indexed(cmd, 6, 0, 1, base, 0);
        }
    } else if (instancing) {
        printf("draw vertexCount=3 instanceCount=2 firstVertex=1 firstInstance=%u indirect=%d\n",
            base_instance, instance_indirect);
        if (parameter_multi) {
            PFN_vkCmdDrawMultiEXT draw_multi = (PFN_vkCmdDrawMultiEXT)
                vkGetDeviceProcAddr(device, "vkCmdDrawMultiEXT");
            CHECK(draw_multi);
            const VkMultiDrawInfoEXT draws[] = {{1, 3}, {1, 3}};
            draw_multi(cmd, 2, draws, 1, base_instance, sizeof(draws[0]));
        } else if (instance_indirect)
            vkCmdDrawIndirect(cmd, indirect, 0, parameter_draw_count, sizeof(VkDrawIndirectCommand));
        else vkCmdDraw(cmd, 3, draw_parameters ? 1 : 2, 1, base_instance);
    } else if (push_constants) {
        CHECK(vkGetInstanceProcAddr(instance, "vkCmdPushConstants"));
        PFN_vkCmdPushConstants push = (PFN_vkCmdPushConstants)
            vkGetDeviceProcAddr(device, "vkCmdPushConstants");
        CHECK(push);
        float green[] = {0,1,0,1};
        const float blue[] = {0,0,1,1};
        const float zero[] = {0,0,0,0};
        if (mixed_push) {
            push(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, zero);
        } else if (dual_push) {
            push(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, green);
            push(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16, zero);
        } else {
            push(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 16, 12, green);
            if (!push_incomplete)
                push(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 28, 4, &green[3]);
        }
        memset(green, 0, sizeof(green));
        vkCmdDraw(cmd, 3, 1, 1, 0);
        if (!push_incomplete) {
            if (mixed_push) {
                const float add_blue[] = {0,0,1,0};
                push(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, add_blue);
            } else if (dual_push) {
                push(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, zero);
                push(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16, blue);
            } else {
                push(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 16, 12, blue);
            }
            vkCmdDraw(cmd, 3, 1, 4, 0);
        }
    } else if (multipass) {
        vkCmdDraw(cmd, 3, 1, 1, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, second);
        vkCmdDraw(cmd, 3, 1, 4, 0);
    } else if (depth) {
        if (depth_read_only)
            vkCmdClearAttachments(cmd, 1, &(VkClearAttachment){.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                .clearValue.depthStencil = {1.0f, 0}}, 1, &(VkClearRect){{{17,6},{3,3}}, 0, 1});
        const int near_first = depth_near_first || depth_read_only;
        if (depth_combined) {
            // Two complete triangles and no instance-dependent shader inputs.
            vkCmdDraw(cmd, 6, 2, 1, 1);
        } else {
            vkCmdDraw(cmd, 3, 1, near_first ? 1 : 4, 0);
            if (!depth_far && !depth_clear_zero) vkCmdDraw(cmd, 3, 1, near_first ? 4 : 1, 0);
        }
    } else if (occlusion) {
        // The second triangle is wholly left of this scissor.
        vkCmdSetScissor(cmd, 0, 1, &(VkRect2D){{19, 6}, {4, 4}});
        vkCmdBeginQuery(cmd, occlusion_pool, 0, 0);
        vkCmdDraw(cmd, 3, 1, 4, 0);
        vkCmdEndQuery(cmd, occlusion_pool, 0);
        for (uint32_t query = 1; query < 3; ++query) {
            const uint32_t side = query == 1 ? 4 : 8;
            vkCmdSetScissor(cmd, 0, 1, &(VkRect2D){{4, 5}, {side, side}});
            vkCmdBeginQuery(cmd, occlusion_pool, query, 0);
            vkCmdDraw(cmd, 3, 1, 1, 0);
            vkCmdEndQuery(cmd, occlusion_pool, query);
        }
    } else {
        printf("draw dynamic=%d vertexCount=%d instanceCount=%d firstVertex=1\n",
            dynamic, dynamic && !mixed_compute ? 6 : 3, dynamic && !mixed_compute ? 2 : 1);
        vkCmdDraw(cmd, dynamic && !mixed_compute ? 6 : 3, dynamic && !mixed_compute ? 2 : 1, 1, 0);
    }
    vkCmdEndRenderPass(cmd);
    if (multipass) {
        CHECK(vkGetInstanceProcAddr(instance, "vkCmdClearAttachments"));
        PFN_vkCmdClearAttachments clear_attachments = (PFN_vkCmdClearAttachments)
            vkGetDeviceProcAddr(device, "vkCmdClearAttachments");
        CHECK(clear_attachments);
        vkCmdBeginRenderPass(cmd, &(VkRenderPassBeginInfo){
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = load_pass, .framebuffer = framebuffer,
            .renderArea = {{1,1},{width-1,height-1}}},
            VK_SUBPASS_CONTENTS_INLINE);
        const VkClearRect rects[] = {{{{2,3},{3,2}}, 0, 1}, {{{8,9},{1,1}}, 0, 1}};
        clear_attachments(cmd, 1, &(VkClearAttachment){
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0,
            .clearValue.color.float32 = {0,0,1,1}},
            2, rects);
        vkCmdEndRenderPass(cmd);
    }
    if (compute_last) {
        compute_vertex_barrier(cmd, vertex, VK_FALSE);
        dispatch_store(cmd, &store);
    }
    if (mixed_compute) vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &(VkMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT}, 0, NULL, 0, NULL);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1,
        &(VkBufferImageCopy){.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {width, height, 1}});
    if (depth_instancing) {
        const VkImageMemoryBarrier depth_to_copy = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = depth_image,
            .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, NULL, 0, NULL, 1, &depth_to_copy);
        vkCmdCopyImageToBuffer(cmd, depth_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1,
            &(VkBufferImageCopy){.bufferOffset = depth_copy_offset,
                .bufferRowLength = depth_row_texels,
                .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                .imageExtent = {width, depth_copy_rows, 1}});
    }
    if (occlusion) {
        const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
        vkCmdCopyQueryPoolResults(cmd, occlusion_pool, 0, 3, buffer, query_offset,
            query_stride, flags | VK_QUERY_RESULT_WAIT_BIT);
        vkCmdCopyQueryPoolResults(cmd, occlusion_pool, 3, 1, buffer, query_offset + 3 * query_stride,
            query_stride, flags);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &(VkMemoryBarrier){.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT},
        0, NULL, 0, NULL);
    if (stale || short_vertex) {
        // Deliberate valid-usage violation. The static bind invalidates just
        // one component; the recorder must catch its missing setter.
        const VkResult end = vkEndCommandBuffer(cmd);
        printf("Expected recording rejection %s vkEndCommandBuffer=%d\n", mode, end);
        CHECK(end == VK_ERROR_INITIALIZATION_FAILED);
    } else {
        VK(vkEndCommandBuffer(cmd));
        VkFence fence;
        VK(vkCreateFence(device, &(VkFenceCreateInfo){.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, NULL, &fence));
        const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1, .pCommandBuffers = &cmd};
        if (push_incomplete) {
            CHECK(vkQueueSubmit(queue, 1, &submit, fence) == VK_ERROR_INITIALIZATION_FAILED);
            CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
            puts("Incomplete push range rejected at queue validation");
            goto release_fence;
        }
        VK(vkQueueSubmit(queue, 1, &submit, fence));
        uint64_t results[4][2] = {{0}};
        if (occlusion) {
            VK(vkGetQueryPoolResults(device, occlusion_pool, 0, 3, sizeof(results), results,
                sizeof(results[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT |
                    VK_QUERY_RESULT_WAIT_BIT));
        }
        VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(5000000000)));
        if (occlusion) {
            CHECK(vkGetQueryPoolResults(device, occlusion_pool, 3, 1, sizeof(results[3]),
                results[3], sizeof(results[3]), VK_QUERY_RESULT_64_BIT |
                    VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY);
            const uint64_t expected[] = {0, 16, 64};
            const uint64_t *copied = copied_queries;
            for (unsigned i = 0; i < 4; ++i) {
                printf("OCCLUSION %u host=%llu/%llu copied=%llu/%llu\n", i,
                    (unsigned long long)results[i][0], (unsigned long long)results[i][1],
                    (unsigned long long)copied[i * 2], (unsigned long long)copied[i * 2 + 1]);
                CHECK(results[i][1] == (i < 3) && copied[i * 2 + 1] == (i < 3));
                if (i < 3) CHECK(results[i][0] == expected[i] && copied[i * 2] == expected[i]);
            }
            CHECK(copied[6] == query_sentinel);
            vkDestroyQueryPool(device, occlusion_pool, NULL);
            puts("PASS exact occlusion counts and availability");
        } else if (draw_parameters) {
            const unsigned char background[] = {255,0,255,255};
            const unsigned char first[] = {indexed ? 32 : 96,64,0,255};
            const unsigned char second[] = {indexed ? 32 : 96,parameter_indirect ? 127 : 64,127,255};
            unsigned covered = 0;
            for (unsigned y = 0; y < height; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    const unsigned char *expected = background;
                    if (y >= 8 && y < 14) {
                        const double half_width = 3.0 * (13.8 - (y + 0.5)) / 5.6;
                        if (fabs((x + 0.5) - 8.0) < half_width) expected = first;
                        if (parameter_draw_count == 2 && fabs((x + 0.5) - 20.0) < half_width)
                            expected = second;
                    }
                    const unsigned char *actual = (const unsigned char *)mapped + 4 * (y * width + x);
                    if (!pixel_matches(actual, expected, expected != background))
                        pixel(mapped, x, y, expected, expected != background);
                    covered += expected != background;
                }
            }
            CHECK(covered == 18 * parameter_draw_count);
            printf("PASS %s all %u pixels (%u covered)\n", mode, width * height, covered);
        } else if (depth_instancing) {
            const unsigned char near_color[4] = {64,127,64,255};
            const unsigned char far_color[4] = {127,64,191,255};
            const unsigned char background[4] = {255,0,255,255};
            const unsigned char *bytes = mapped;
            unsigned coverage = 0, mismatches = 0;
            for (unsigned row = 0; row < depth_copy_rows; ++row) {
                for (unsigned col = 0; col < depth_row_texels; ++col) {
                    uint16_t actual;
                    memcpy(&actual, bytes + depth_copy_offset +
                        (row * depth_row_texels + col) * sizeof(actual), sizeof(actual));
                    if (col >= width) {
                        CHECK(actual == 0xa5a5);
                        continue;
                    }
                    const double x = col + 0.5, y = row + 0.5;
                    const int inside = y >= 8.2 && y < 13.8 &&
                        fabs(x - 14.0) < 3.0 * (13.8 - y) / 5.6;
                    coverage += inside;
                    const unsigned char *actual_color = bytes + 4 * (row * width + col);
                    const unsigned char *expected = inside ?
                        (depth_instance_read_only ? far_color : near_color) : background;
                    const uint16_t want = inside && !depth_instance_read_only ? 0 : UINT16_MAX;
                    if (actual != want || !pixel_matches(actual_color, expected, inside)) {
                        if (mismatches < 6)
                            printf("Depth mismatch (%u,%u) z=%u expected=%u RGBA=%u,%u,%u,%u\n",
                                col, row, actual, want, actual_color[0], actual_color[1],
                                actual_color[2], actual_color[3]);
                        ++mismatches;
                    }
                }
            }
            printf("D16 instance scene %s coverage=%u pairs=%u mismatches=%u writes=%d\n",
                mode, coverage, width * depth_copy_rows, mismatches, !depth_instance_read_only);
            CHECK(coverage && !mismatches);
            printf("PASS %s exact D16 and color readback\n", mode);
        } else if (instancing) {
            const unsigned char background[4] = {255,0,255,255};
            const unsigned char colors[][4] = {
                {0,191,128,255}, {64,128,64,255}, {128,64,191,255}, {64,191,128,255},
            };
            const unsigned lo = (ids_only || instance_zero) ? 0 : 1;
            const unsigned hi = ids_only ? 3 : lo + 1;
            char capture[64];
            CHECK(snprintf(capture, sizeof(capture), "%s.rgba", mode) > 0);
            FILE *out = fopen(capture, "wb");
            CHECK(out && fwrite(mapped, 1, pixel_bytes, out) == pixel_bytes && fclose(out) == 0);
            unsigned low_count = 0, high_count = 0, background_count = 0, unexpected = 0;
            for (unsigned i = 0; i < width * height; ++i) {
                const unsigned char *actual = (const unsigned char *)mapped + 4 * i;
                // The interpolated RGB values can lie one UNORM bit apart.
                if (pixel_matches(actual, colors[lo], 1)) ++low_count;
                else if (pixel_matches(actual, colors[hi], 1)) ++high_count;
                else if (pixel_matches(actual, background, 0)) ++background_count;
                else {
                    if (unexpected < 12)
                        printf("Unexpected pixel (%u,%u): %u %u %u %u\n",
                            i % width, i / width, actual[0], actual[1], actual[2], actual[3]);
                    ++unexpected;
                }
            }
            printf("Scene %s firstInstance=%u low=%u high=%u background=%u unexpected=%u\n",
                mode, base_instance, low_count, high_count, background_count, unexpected);
            CHECK(low_count && high_count && background_count && !unexpected);
            printf("PASS %s firstInstance=%u pixel palette\n", mode, base_instance);
        } else if (depth) {
            const unsigned char blue = depth_far || depth_read_only ? 96 : 32;
            const unsigned char magenta[] = {255,0,255,255};
            // The green push draw is near. The later blue draw is occluded.
            const unsigned char drawn[] = {depth_push ? 0 : depth_uniform ? 96 : 48,
                depth_push ? 255 : depth_uniform ? 143 : 0,
                depth_push ? 0 : depth_uniform ? 64 : blue, 255};
            pixel(mapped, 18, 7, depth_clear_zero ? magenta : drawn, 0);
            pixel(mapped, 1, 1, magenta, 0);
            pixel(mapped, 24, 3, magenta, 0);
            if (depth_read_only) pixel(mapped, 21, 7, magenta, 0);
            printf("PASS %s exact depth pixels\n", mode);
        } else if (tiny_static || tiny_dynamic) {
            const unsigned char magenta[] = {255,0,255,255};
            pixel(mapped, 0, 0, magenta, 0);
            pixel(mapped, x_origin + 18, y_origin + 7, magenta, 0);
            pixel(mapped, x_origin + 6, y_origin + 14, magenta, 0);
        } else {
            if (push_constants) {
                const unsigned char green[] = {0,255,0,255}, blue[] = {0,0,255,255};
                const unsigned char magenta[] = {255,0,255,255}, cyan[] = {0,255,255,255};
                pixel(mapped, x_origin + 18, y_origin + 7, green, 0);
                pixel(mapped, x_origin + 6, y_origin + 14, mixed_push ? cyan : blue, 0);
                pixel(mapped, 0, 0, magenta, 0);
                pixel(mapped, x_origin + 7, y_origin + 16, magenta, 0);
            } else if (uniform) {
                const unsigned char green[] = {0,255,0,255}, magenta[] = {255,0,255,255};
                pixel(mapped, x_origin + 18, y_origin + 7, green, 0);
                pixel(mapped, x_origin + 6, y_origin + 14, green, 0);
                pixel(mapped, 0, 0, magenta, 0);
                pixel(mapped, x_origin + 7, y_origin + 16, magenta, 0);
            } else {
                check_pixels(mapped, dynamic && !mixed_compute);
            }
            if (multipass) {
                const unsigned char blue[] = {0,0,255,255}, magenta[] = {255,0,255,255};
                pixel(mapped, 2, 3, blue, 0);
                pixel(mapped, 4, 4, blue, 0);
                pixel(mapped, 8, 9, blue, 0);
                pixel(mapped, 1, 3, magenta, 0);
                pixel(mapped, 5, 4, magenta, 0);
                pixel(mapped, 2, 5, magenta, 0);
            }
        }
        if (mixed_compute) {
            // The store changes the third vertex's X coordinate. This pixel is
            // covered only when the draw reads the original vertex.
            pixel(mapped, x_origin + 22, y_origin + 13, compute_first ? (const unsigned char[]){255,0,255,255} :
                (const unsigned char[]){90,40,64,255}, compute_first ? 0 : 1);
            VK(vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &vertex_data));
            unsigned char expected_vertices[sizeof(vertices)];
            memcpy(expected_vertices, vertices, sizeof(vertices));
            memcpy(expected_vertices + 48, (const unsigned char[]){60,0,0,0}, 4);
            for (VkDeviceSize i = 0; i < vertex_bytes; ++i) {
                const unsigned char expected = i < sizeof(vertices) ? expected_vertices[i] : 0xa5;
                CHECK(((const unsigned char *)vertex_data)[i] == expected);
            }
            vkUnmapMemory(device, vertex_memory);
            printf("MIXED_READBACK=PASS order=%s bytes=%llu\n", compute_first ? "compute-draw" :
                "draw-compute", (unsigned long long)vertex_bytes);
        }

release_fence:
        vkDestroyFence(device, fence, NULL);
    }
    vkDestroyCommandPool(device, pool, NULL);
    if (indirect) {
        vkDestroyBuffer(device, indirect, NULL);
        vkFreeMemory(device, indirect_memory, NULL);
    }
    vkDestroyPipeline(device, second, NULL);
    vkDestroyPipeline(device, mixed, NULL);
    if (mixed_compute) {
        vkDestroyPipeline(device, store.pipeline, NULL);
        vkDestroyPipelineLayout(device, store.layout, NULL);
        vkDestroyDescriptorPool(device, store.pool, NULL);
        vkDestroyDescriptorSetLayout(device, store.set_layout, NULL);
    }
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    if (uniform) {
        vkDestroyDescriptorPool(device, uniform_pool, NULL);
        vkDestroyDescriptorSetLayout(device, uniform_layout, NULL);
        vkDestroyBuffer(device, uniform_buffer, NULL);
        vkFreeMemory(device, uniform_memory, NULL);
    }
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, vs, NULL);
    vkUnmapMemory(device, shared_memory);
    vkDestroyBuffer(device, buffer, NULL);
    vkDestroyBuffer(device, vertex, NULL);
    vkFreeMemory(device, vertex_memory, NULL);
    if (indexed && !shared_index) {
        vkDestroyBuffer(device, index, NULL);
        vkFreeMemory(device, index_memory, NULL);
    }
    vkDestroyFramebuffer(device, framebuffer, NULL);
    vkDestroyRenderPass(device, load_pass, NULL);
    vkDestroyRenderPass(device, pass, NULL);
    if (depth) {
        vkDestroyImageView(device, depth_view, NULL);
        vkDestroyImage(device, depth_image, NULL);
        vkFreeMemory(device, depth_memory, NULL);
    }
    vkDestroyImageView(device, view, NULL);
    vkDestroyImage(device, image, NULL);
    vkFreeMemory(device, shared_memory, NULL);
    CHECK(made_allocations == scene_allocations);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
