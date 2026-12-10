// SPDX-License-Identifier: MIT
#ifdef OSVGPU_WDDM_FIXTURE
#include "vk_interop_fixture_dispatch.hpp"
#endif
#include "vk_present_scene.hpp"
#include <cstdint>

static uint32_t interop_pixel(unsigned x)
{
    return x < width / 2 ? 0xff0000ffu : 0xff00ff00u;
}

#ifdef OSVGPU_WDDM_FIXTURE
#include "vk_interop_fixture.hpp"
#else
#include "vk_interop_d3d11.hpp"
#endif

namespace {
constexpr VkFormat texture_format = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto memory_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
constexpr auto fence_handle_type = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;

template<class T> T load(PFN_vkVoidFunction fn, const char *name)
{
    require(fn != nullptr, name);
    return reinterpret_cast<T>(fn);
}
#define INSTANCE(name) load<PFN_##name>(vkGetInstanceProcAddr(context.instance, #name), #name)
#define DEVICE(name) load<PFN_##name>(vkGetDeviceProcAddr(context.dev, #name), #name)

struct NtHandle {
    HANDLE value{};
    ~NtHandle() { if (value) CloseHandle(value); }
    void close() { if (value) CloseHandle(value); value = nullptr; }
};

LUID open_vulkan(Context &context)
{
    const char *instances[] = {
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,
    };
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.enabledExtensionCount = ARRAYSIZE(instances);
    ci.ppEnabledExtensionNames = instances;
    VK(vkCreateInstance(&ci, nullptr, &context.instance));
    uint32_t count{};
    VK(vkEnumeratePhysicalDevices(context.instance, &count, nullptr));
    std::vector<VkPhysicalDevice> adapters(count);
    VK(vkEnumeratePhysicalDevices(context.instance, &count, adapters.data()));
    for (auto adapter : adapters) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(adapter, &props);
        if (std::strstr(props.deviceName, "Open Source vGPU")) context.gpu = adapter;
    }
    require(context.gpu, "project ICD absent");
    VkPhysicalDeviceIDProperties identity{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &identity};
    INSTANCE(vkGetPhysicalDeviceProperties2KHR)(context.gpu, &props);
    require(identity.deviceLUIDValid, "Vulkan adapter LUID");
    LUID luid{};
    std::memcpy(&luid, identity.deviceLUID, sizeof(luid));

    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
    INSTANCE(vkGetPhysicalDeviceFeatures2KHR)(context.gpu, &features);
    require(timeline.timelineSemaphore, "timeline semaphore feature");
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkPhysicalDeviceExternalSemaphoreInfo external_semaphore{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, &type, fence_handle_type};
    VkExternalSemaphoreProperties semaphore_properties{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    INSTANCE(vkGetPhysicalDeviceExternalSemaphorePropertiesKHR)(
        context.gpu, &external_semaphore, &semaphore_properties);
    const auto semaphore_features = VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT |
        VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT;
    require((semaphore_properties.externalSemaphoreFeatures & semaphore_features) == semaphore_features,
        "external fence capabilities");

    VkPhysicalDeviceExternalImageFormatInfo external_image{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, nullptr, memory_handle_type};
    VkPhysicalDeviceImageFormatInfo2 format{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &external_image};
    format.format = texture_format;
    format.type = VK_IMAGE_TYPE_2D;
    format.tiling = VK_IMAGE_TILING_LINEAR;
    format.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkExternalImageFormatProperties image_external{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 image_properties{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &image_external};
    VK(INSTANCE(vkGetPhysicalDeviceImageFormatProperties2KHR)(context.gpu, &format, &image_properties));
    const auto external_features = VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT |
        VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
    require((image_external.externalMemoryProperties.externalMemoryFeatures & external_features) ==
        external_features, "external texture capabilities");

    const float priority = 1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char *extensions[] = {
        VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,
        VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
    };
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &timeline};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = ARRAYSIZE(extensions);
    device.ppEnabledExtensionNames = extensions;
    VK(vkCreateDevice(context.gpu, &device, nullptr, &context.dev));
    vkGetDeviceQueue(context.dev, 0, 0, &context.queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VK(vkCreateCommandPool(context.dev, &pool, nullptr, &context.pool));
    return luid;
}

VkImage shared_image(Context &context, VkImageUsageFlags use, HANDLE import, NtHandle *exported)
{
    const auto device = context.dev;
    VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    external.handleTypes = memory_handle_type;
    VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = texture_format;
    create.extent = {width, height, 1};
    create.mipLevels = create.arrayLayers = 1;
    create.samples = VK_SAMPLE_COUNT_1_BIT;
    create.tiling = VK_IMAGE_TILING_LINEAR;
    create.usage = use;
    VkImage image{};
    VK(vkCreateImage(device, &create, nullptr, &image));
    context.cleanup.emplace_back([=]{vkDestroyImage(device, image, nullptr);});
    VkMemoryDedicatedRequirements dedicated_req{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedicated_req};
    VkImageMemoryRequirementsInfo2 req_info{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, nullptr, image};
    DEVICE(vkGetImageMemoryRequirements2KHR)(device, &req_info, &requirements);
    uint32_t allowed = requirements.memoryRequirements.memoryTypeBits;
    require(dedicated_req.requiresDedicatedAllocation && allowed, "dedicated image requirements");
    VkImportMemoryWin32HandleInfoKHR import_info{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    import_info.handleType = memory_handle_type;
    import_info.handle = import;
    VkExportMemoryAllocateInfo export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    export_info.handleTypes = memory_handle_type;
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.image = image;
    if (import) {
        VkMemoryWin32HandlePropertiesKHR props{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        VK(DEVICE(vkGetMemoryWin32HandlePropertiesKHR)(device, memory_handle_type, import, &props));
        allowed &= props.memoryTypeBits;
        require(allowed, "compatible external memory type");
        dedicated.pNext = &import_info;
    } else {
        dedicated.pNext = &export_info;
    }
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated};
    alloc.allocationSize = requirements.memoryRequirements.size;
    while (!(allowed & (1u << alloc.memoryTypeIndex))) ++alloc.memoryTypeIndex;
    VkDeviceMemory memory{};
    VK(vkAllocateMemory(device, &alloc, nullptr, &memory));
    context.cleanup.back() = [=]{vkDestroyImage(device, image, nullptr); vkFreeMemory(device, memory, nullptr);};
    VK(vkBindImageMemory(device, image, memory, 0));
    if (exported) {
        VkMemoryGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        get.memory = memory;
        get.handleType = memory_handle_type;
        VK(DEVICE(vkGetMemoryWin32HandleKHR)(device, &get, &exported->value));
    }
    return image;
}

VkSemaphore timeline_fence(Context &context, HANDLE import, NtHandle *exported)
{
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkExportSemaphoreCreateInfo external{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    external.handleTypes = fence_handle_type;
    if (exported) type.pNext = &external;
    VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    VkSemaphore semaphore{};
    const auto device = context.dev;
    VK(vkCreateSemaphore(device, &create, nullptr, &semaphore));
    const auto destroy = DEVICE(vkDestroySemaphore);
    context.cleanup.emplace_back([=]{destroy(device, semaphore, nullptr);});
    if (import) {
        VkImportSemaphoreWin32HandleInfoKHR open{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        open.semaphore = semaphore;
        open.handleType = fence_handle_type;
        open.handle = import;
        VK(DEVICE(vkImportSemaphoreWin32HandleKHR)(device, &open));
    }
    if (exported) {
        VkSemaphoreGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
        get.semaphore = semaphore;
        get.handleType = fence_handle_type;
        VK(DEVICE(vkGetSemaphoreWin32HandleKHR)(device, &get, &exported->value));
    }
    return semaphore;
}

void setup_sample(Scene &scene, VkImage source, VkImage destination)
{
    auto &c = scene.c;
    const auto dev = c.dev;
    const auto texture = c.view(source, texture_format, VK_IMAGE_ASPECT_COLOR_BIT);
    const auto target = c.view(destination, texture_format, VK_IMAGE_ASPECT_COLOR_BIT);
    VkAttachmentDescription attachment{};
    attachment.format = texture_format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference ref{0, attachment.finalLayout};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    VkRenderPassCreateInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    render.attachmentCount = render.subpassCount = 1;
    render.pAttachments = &attachment;
    render.pSubpasses = &subpass;
    VK(vkCreateRenderPass(dev, &render, nullptr, &scene.pass));
    const auto pass = scene.pass;
    c.cleanup.emplace_back([=]{vkDestroyRenderPass(dev, pass, nullptr);});
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &target;
    framebuffer.width = width;
    framebuffer.height = height;
    framebuffer.layers = 1;
    VK(vkCreateFramebuffer(dev, &framebuffer, nullptr, &scene.fb));
    const auto fb = scene.fb;
    c.cleanup.emplace_back([=]{vkDestroyFramebuffer(dev, fb, nullptr);});

    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.maxAnisotropy = 1;
    VkSampler sampler{};
    VK(vkCreateSampler(dev, &sampler_info, nullptr, &sampler));
    c.cleanup.emplace_back([=]{vkDestroySampler(dev, sampler, nullptr);});
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.bindingCount = 1;
    layout.pBindings = &binding;
    VK(vkCreateDescriptorSetLayout(dev, &layout, nullptr, &scene.dsl));
    const auto set_layout = scene.dsl;
    c.cleanup.emplace_back([=]{vkDestroyDescriptorSetLayout(dev, set_layout, nullptr);});
    VkDescriptorPoolSize slots{binding.descriptorType, 1};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &slots;
    VkDescriptorPool pool{};
    VK(vkCreateDescriptorPool(dev, &pool_info, nullptr, &pool));
    c.cleanup.emplace_back([=]{vkDestroyDescriptorPool(dev, pool, nullptr);});
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = pool;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &set_layout;
    VK(vkAllocateDescriptorSets(dev, &alloc, &scene.descriptors));
    VkDescriptorImageInfo sampled{sampler, texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = scene.descriptors;
    write.descriptorCount = 1;
    write.descriptorType = binding.descriptorType;
    write.pImageInfo = &sampled;
    vkUpdateDescriptorSets(dev, 1, &write, 0, nullptr);

    const float vertices[][4] = {
        {-1,-1,0,1}, {1,-1,1,1}, {1,1,1,1},
        {-1,-1,0,1}, {1,1,1,1}, {-1,1,0,1},
    };
    VkBufferCreateInfo vertex{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    vertex.size = sizeof(vertices);
    vertex.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VK(vkCreateBuffer(dev, &vertex, nullptr, &scene.vb));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev, scene.vb, &req);
    auto memory = c.memory(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const auto vb = scene.vb;
    c.cleanup.emplace_back([=]{vkDestroyBuffer(dev, vb, nullptr); vkFreeMemory(dev, memory, nullptr);});
    VK(vkBindBufferMemory(dev, vb, memory, 0));
    void *mapped{};
    VK(vkMapMemory(dev, memory, 0, sizeof(vertices), 0, &mapped));
    std::memcpy(mapped, vertices, sizeof(vertices));
    vkUnmapMemory(dev, memory);
}

void transfer_ownership(VkCommandBuffer command, VkImage image, VkImageLayout layout, bool acquire)
{
    const bool sample = layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkPipelineStageFlags stage = sample ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT :
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkAccessFlags access = sample ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = image;
    barrier.subresourceRange = color;
    barrier.oldLayout = acquire ? VK_IMAGE_LAYOUT_GENERAL : layout;
    barrier.newLayout = acquire ? layout : VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : 0;
    barrier.dstQueueFamilyIndex = acquire ? 0 : VK_QUEUE_FAMILY_EXTERNAL;
    barrier.srcAccessMask = acquire ? 0 : access;
    barrier.dstAccessMask = acquire ? access : 0;
    vkCmdPipelineBarrier(command,
        acquire ? VkPipelineStageFlags{VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT} : stage,
        acquire ? stage : VkPipelineStageFlags{VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT},
        0, 0, nullptr, 0, nullptr, 1, &barrier);
}

void run_interop()
{
    ForeignInterop foreign;
    Context context;
    foreign.open(open_vulkan(context));
    NtHandle input_texture{foreign.make_input()}, input_fence{foreign.make_input_fence()};
    NtHandle output_texture, output_fence;
    const auto input = shared_image(context, VK_IMAGE_USAGE_SAMPLED_BIT, input_texture.value, nullptr);
    const auto output = shared_image(context, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, nullptr, &output_texture);
    const auto wait = timeline_fence(context, input_fence.value, nullptr);
    const auto signal = timeline_fence(context, nullptr, &output_fence);
    foreign.open_output(output_texture.value, output_fence.value);
    input_texture.close();
    input_fence.close();
    output_texture.close();
    output_fence.close();

    Scene scene(context);
    setup_sample(scene, input, output);
    const auto pipeline = scene.pipeline(true, false, false);
    auto command = context.begin();
    transfer_ownership(command, input, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true);
    transfer_ownership(command, output, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, true);
    VkClearValue clear{};
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass = scene.pass;
    render.framebuffer = scene.fb;
    render.renderArea = {{0,0}, extent};
    render.clearValueCount = 1;
    render.pClearValues = &clear;
    vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(command, 0, 1, &scene.vb, &offset);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, scene.layout,
        0, 1, &scene.descriptors, 0, nullptr);
    vkCmdDraw(command, 6, 1, 0, 0);
    vkCmdEndRenderPass(command);
    transfer_ownership(command, input, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
    transfer_ownership(command, output, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, false);
    VK(vkEndCommandBuffer(command));

    const uint64_t in_value = 1, out_value = 7;
    VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    timeline.waitSemaphoreValueCount = timeline.signalSemaphoreValueCount = 1;
    timeline.pWaitSemaphoreValues = &in_value;
    timeline.pSignalSemaphoreValues = &out_value;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline};
    submit.waitSemaphoreCount = submit.signalSemaphoreCount = submit.commandBufferCount = 1;
    submit.pWaitSemaphores = &wait;
    submit.pSignalSemaphores = &signal;
    submit.pWaitDstStageMask = &stage;
    submit.pCommandBuffers = &command;
    VK(vkQueueSubmit(context.queue, 1, &submit, VK_NULL_HANDLE));
    context.submission_pending = true;
    const auto await = DEVICE(vkWaitSemaphoresKHR);
    VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    info.semaphoreCount = 1;
    info.pSemaphores = &signal;
    info.pValues = &out_value;
    require(await(context.dev, &info, 0) == VK_TIMEOUT, "foreign wait released too early");
    foreign.signal_input(in_value);
    VK(await(context.dev, &info, 3000000000ull));
    VK(vkQueueWaitIdle(context.queue));
    context.submission_pending = false;
    uint64_t observed{};
    VK(DEVICE(vkGetSemaphoreCounterValueKHR)(context.dev, signal, &observed));
    require(observed == out_value, "Vulkan export counter value");
    foreign.verify_output(out_value);

    // Independent local timeline uses the same monitored-fence backing.
    const auto local = timeline_fence(context, nullptr, nullptr);
    VkSemaphoreSignalInfo increment{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, local, 3};
    VK(DEVICE(vkSignalSemaphoreKHR)(context.dev, &increment));
    VK(DEVICE(vkGetSemaphoreCounterValueKHR)(context.dev, local, &observed));
    require(observed == 3, "local monitored timeline value");
}
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        run_interop();
        std::puts("RESULT vk_interop PASS");
        return 0;
    } catch (const std::exception &error) {
        std::printf("RESULT vk_interop FAIL reason=%s\n", error.what());
        return 1;
    }
}
