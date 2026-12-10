// SPDX-License-Identifier: MIT

namespace {
struct Device {
    PFN_vkGetDeviceProcAddr gdp;
    VkDevice handle;

    template<class Fn> Fn get(const char *name) const
    {
        const auto fn = reinterpret_cast<Fn>(gdp(handle, name));
        require(fn != nullptr, name);
        return fn;
    }
    ~Device()
    {
        get<PFN_vkDestroyDevice>("vkDestroyDevice")(handle, nullptr);
    }
};

void check_timeline(const Device &device, VkQueue queue)
{
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 2;
    VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    VkSemaphore semaphore{};
    require(device.get<PFN_vkCreateSemaphore>("vkCreateSemaphore")(device.handle,
        &create, nullptr, &semaphore) == VK_SUCCESS, "create timeline semaphore");
    const auto counter = device.get<PFN_vkGetSemaphoreCounterValueKHR>("vkGetSemaphoreCounterValueKHR");
    const auto wait = device.get<PFN_vkWaitSemaphoresKHR>("vkWaitSemaphoresKHR");
    const auto signal = device.get<PFN_vkSignalSemaphoreKHR>("vkSignalSemaphoreKHR");
    uint64_t value{};
    require(counter(device.handle, semaphore, &value) == VK_SUCCESS && value == 2,
        "timeline initial value");
    const uint64_t host_value = 3, queue_value = 4;
    VkSemaphoreWaitInfo waiter{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    waiter.semaphoreCount = 1;
    waiter.pSemaphores = &semaphore;
    waiter.pValues = &queue_value;
    require(wait(device.handle, &waiter, 0) == VK_TIMEOUT, "timeline poll");
    VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    timeline.waitSemaphoreValueCount = timeline.signalSemaphoreValueCount = 1;
    timeline.pWaitSemaphoreValues = &host_value;
    timeline.pSignalSemaphoreValues = &queue_value;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline};
    submit.waitSemaphoreCount = submit.signalSemaphoreCount = 1;
    submit.pWaitSemaphores = submit.pSignalSemaphores = &semaphore;
    submit.pWaitDstStageMask = &stage;
    require(device.get<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_SUCCESS, "submit timeline wait and signal");
    require(wait(device.handle, &waiter, 0) == VK_TIMEOUT, "timeline submission awaits host");
    VkSemaphoreSignalInfo host_signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
    host_signal.semaphore = semaphore;
    host_signal.value = host_value;
    require(signal(device.handle, &host_signal) == VK_SUCCESS, "timeline host signal");
    require(wait(device.handle, &waiter, UINT64_C(1000000000)) == VK_SUCCESS &&
        counter(device.handle, semaphore, &value) == VK_SUCCESS && value == queue_value,
        "timeline queue signal");
    device.get<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device.handle, semaphore, nullptr);
}

void check_descriptor_arrays(const Device &device)
{
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_SAMPLER, 2,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo create{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    create.bindingCount = 1;
    create.pBindings = &binding;
    VkDescriptorSetLayoutSupport support{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
    device.get<PFN_vkGetDescriptorSetLayoutSupportKHR>("vkGetDescriptorSetLayoutSupportKHR")(
        device.handle, &create, &support);
    require(support.supported, "fixed-count descriptor array layout support");
    VkDescriptorSetLayout layout{};
    const auto create_layout = device.get<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout");
    require(create_layout(device.handle, &create, nullptr, &layout) == VK_SUCCESS,
        "create fixed-count descriptor array layout");
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_SAMPLER, 2};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    VkDescriptorPool pool{};
    require(device.get<PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool")(device.handle,
        &pool_info, nullptr, &pool) == VK_SUCCESS, "create descriptor pool");
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = pool;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &layout;
    VkDescriptorSet set{};
    require(device.get<PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets")(device.handle,
        &alloc, &set) == VK_SUCCESS, "allocate fixed-count descriptor array");
    device.get<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool")(device.handle, pool, nullptr);
    device.get<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout")(device.handle,
        layout, nullptr);
}

void check_host_query_reset(const Device &device, VkQueue queue)
{
    VkQueryPoolCreateInfo query{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    query.queryType = VK_QUERY_TYPE_TIMESTAMP;
    query.queryCount = 2;
    VkQueryPool pool{};
    require(device.get<PFN_vkCreateQueryPool>("vkCreateQueryPool")(device.handle, &query, nullptr,
        &pool) == VK_SUCCESS, "create timestamp query pool");
    const auto reset = device.get<PFN_vkResetQueryPoolEXT>("vkResetQueryPoolEXT");
    reset(device.handle, pool, 0, 2);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool commands{};
    require(device.get<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device.handle, &pool_info,
        nullptr, &commands) == VK_SUCCESS, "create command pool");
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = commands;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkCommandBuffer command{};
    require(device.get<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device.handle,
        &alloc, &command) == VK_SUCCESS, "allocate timestamp command buffer");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    require(device.get<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &begin) == VK_SUCCESS,
        "begin timestamp command buffer");
    const auto write = device.get<PFN_vkCmdWriteTimestamp>("vkCmdWriteTimestamp");
    write(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, 0);
    write(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, 1);
    require(device.get<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command) == VK_SUCCESS,
        "end timestamp command buffer");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    require(device.get<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_SUCCESS, "submit timestamps");
    require(device.get<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(queue) == VK_SUCCESS, "wait for timestamps");
    const auto results = device.get<PFN_vkGetQueryPoolResults>("vkGetQueryPoolResults");
    uint64_t values[2]{};
    require(results(device.handle, pool, 0, 2, sizeof(values), values, sizeof(values[0]),
        VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && values[0] && values[1] > values[0],
        "timestamps available");
    reset(device.handle, pool, 0, 1);
    require(results(device.handle, pool, 0, 1, sizeof(values[0]), values, sizeof(values[0]),
        VK_QUERY_RESULT_64_BIT) == VK_NOT_READY, "reset query unavailable");
    require(results(device.handle, pool, 1, 1, sizeof(values[0]), values, sizeof(values[0]),
        VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && values[0] == values[1],
        "neighbor query preserved");
    device.get<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device.handle, commands, nullptr);
    device.get<PFN_vkDestroyQueryPool>("vkDestroyQueryPool")(device.handle, pool, nullptr);
}

void check_dedicated_buffer(const Device &device)
{
    const auto create = device.get<PFN_vkCreateBuffer>("vkCreateBuffer");
    const auto destroy = device.get<PFN_vkDestroyBuffer>("vkDestroyBuffer");
    const auto bind = device.get<PFN_vkBindBufferMemory>("vkBindBufferMemory");
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 4096;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer intended{}, other{};
    require(create(device.handle, &info, nullptr, &intended) == VK_SUCCESS &&
        create(device.handle, &info, nullptr, &other) == VK_SUCCESS, "create dedicated allocation buffers");
    VkMemoryRequirements requirements{};
    device.get<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(
        device.handle, intended, &requirements);
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.buffer = intended;
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated};
    allocate.allocationSize = requirements.size;
    VkDeviceMemory memory{};
    require(device.get<PFN_vkAllocateMemory>("vkAllocateMemory")(device.handle, &allocate,
        nullptr, &memory) == VK_SUCCESS, "allocate dedicated buffer memory");
    require(bind(device.handle, other, memory, 0) != VK_SUCCESS, "dedicated memory rejects unrelated buffer");
    require(bind(device.handle, intended, memory, 0) == VK_SUCCESS, "dedicated memory binds its buffer");
    destroy(device.handle, other, nullptr);
    destroy(device.handle, intended, nullptr);
    device.get<PFN_vkFreeMemory>("vkFreeMemory")(device.handle, memory, nullptr);
}

struct BoundImage {
    const Device &device;
    VkImage image{};
    VkDeviceMemory memory{};
    VkDeviceSize allocation_size{};

    BoundImage(const Device &owner, const VkImageCreateInfo &info) : device(owner)
    {
        require(device.get<PFN_vkCreateImage>("vkCreateImage")(device.handle, &info,
            nullptr, &image) == VK_SUCCESS, "create test image");
        VkMemoryRequirements requirements{};
        device.get<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(
            device.handle, image, &requirements);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation_size = allocate.allocationSize = requirements.size;
        require(device.get<PFN_vkAllocateMemory>("vkAllocateMemory")(device.handle, &allocate,
            nullptr, &memory) == VK_SUCCESS, "allocate image memory");
        require(device.get<PFN_vkBindImageMemory>("vkBindImageMemory")(device.handle, image,
            memory, 0) == VK_SUCCESS, "bind image memory");
    }
    ~BoundImage()
    {
        device.get<PFN_vkDestroyImage>("vkDestroyImage")(device.handle, image, nullptr);
        device.get<PFN_vkFreeMemory>("vkFreeMemory")(device.handle, memory, nullptr);
    }
    void *map() const
    {
        void *bytes{};
        require(device.get<PFN_vkMapMemory>("vkMapMemory")(device.handle, memory, 0,
            VK_WHOLE_SIZE, 0, &bytes) == VK_SUCCESS, "map image memory");
        return bytes;
    }
    void unmap() const
    {
        device.get<PFN_vkUnmapMemory>("vkUnmapMemory")(device.handle, memory);
    }
};
VkImageCreateInfo test_image_info()
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {32, 8, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    return info;
}

void check_image_format_list(const Device &device)
{
    const auto create_view = device.get<PFN_vkCreateImageView>("vkCreateImageView");
    const auto destroy_view = device.get<PFN_vkDestroyImageView>("vkDestroyImageView");
    auto info = test_image_info();
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    list.viewFormatCount = 1;
    info.pNext = &list;
    const VkFormat other = VK_FORMAT_B8G8R8A8_UNORM;
    for (auto *format : {static_cast<const VkFormat *>(&info.format), &other}) {
        list.pViewFormats = format;
        BoundImage image(device, info);
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = info.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView handle{};
        const auto result = create_view(device.handle, &view, nullptr, &handle);
        if (*format == info.format) {
            require(result == VK_SUCCESS, "listed image view format succeeds");
            destroy_view(device.handle, handle, nullptr);
        } else {
            require(result == VK_ERROR_FEATURE_NOT_PRESENT && !handle,
                "image view format excluded by list");
        }
    }
}

void check_volume_copy(const Device &device)
{
    auto info = test_image_info();
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    info.arrayLayers = 2;
    BoundImage input(device, info), output(device, info);
    info.arrayLayers = 1;
    info.extent.depth = 2;
    info.imageType = VK_IMAGE_TYPE_3D;
    BoundImage volume(device, info);
    const auto layout = device.get<PFN_vkGetImageSubresourceLayout>("vkGetImageSubresourceLayout");
    const VkImageSubresource first{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout bytes{};
    layout(device.handle, input.image, &first, &bytes);
    auto *mapped = static_cast<uint8_t *>(input.map());
    const size_t plane_size = info.extent.width * info.extent.height * 4;
    require(bytes.arrayPitch >= plane_size && bytes.offset + bytes.arrayPitch + plane_size <=
        input.allocation_size, "array plane backing");
    std::memset(mapped + bytes.offset, 0x21, plane_size);
    std::memset(mapped + bytes.offset + bytes.arrayPitch, 0x97, plane_size);
    input.unmap();

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    require(device.get<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device.handle,
        &pool_info, nullptr, &pool) == VK_SUCCESS, "create array copy command pool");
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkCommandBuffer command{};
    require(device.get<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device.handle,
        &alloc, &command) == VK_SUCCESS, "allocate array copy command buffer");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    require(device.get<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &begin) == VK_SUCCESS,
        "begin array copy");
    const auto barrier = device.get<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    const auto transition = [&](VkImage image, uint32_t layers) {
        VkImageMemoryBarrier change{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        change.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        change.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        change.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
        change.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        change.srcQueueFamilyIndex = change.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        change.image = image;
        change.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
        barrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &change);
    };
    transition(input.image, 2);
    transition(output.image, 2);
    transition(volume.image, 1);
    const auto copy = device.get<PFN_vkCmdCopyImage>("vkCmdCopyImage");
    VkImageCopy region{};
    region.extent = info.extent;
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 2};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy(command, input.image, VK_IMAGE_LAYOUT_GENERAL, volume.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    VkMemoryBarrier transfer{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT};
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &transfer, 0, nullptr, 0, nullptr);
    std::swap(region.srcSubresource, region.dstSubresource);
    copy(command, volume.image, VK_IMAGE_LAYOUT_GENERAL, output.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    transfer.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &transfer, 0, nullptr, 0, nullptr);
    require(device.get<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command) == VK_SUCCESS,
        "end array copy");
    VkQueue queue{};
    device.get<PFN_vkGetDeviceQueue>("vkGetDeviceQueue")(device.handle, 0, 0, &queue);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    require(device.get<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submit, VK_NULL_HANDLE) ==
        VK_SUCCESS, "submit array slice round-trip");
    require(device.get<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(queue) == VK_SUCCESS, "wait for array copy");
    layout(device.handle, output.image, &first, &bytes);
    mapped = static_cast<uint8_t *>(output.map());
    require(bytes.arrayPitch >= plane_size && bytes.offset + bytes.arrayPitch + plane_size <=
        output.allocation_size, "output array plane backing");
    for (size_t i = 0; i < plane_size; ++i)
        require(mapped[bytes.offset + i] == 0x21 && mapped[bytes.offset + bytes.arrayPitch + i] == 0x97,
            "array and volume slice order");
    output.unmap();
    device.get<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device.handle, pool, nullptr);
}

void check_extension_dispatch(Loader &api, VkPhysicalDevice physical,
    const vk_caps::Snapshot &snapshot, VkDeviceCreateInfo create)
{
    std::vector<const char *> names;
    for (const auto &extension : snapshot.device_extensions)
        names.push_back(extension.extensionName);
    create.enabledExtensionCount = static_cast<uint32_t>(names.size());
    create.ppEnabledExtensionNames = names.data();
    VkDevice handle{};
    require(api.get<PFN_vkCreateDevice>("vkCreateDevice")(physical, &create, nullptr, &handle) ==
        VK_SUCCESS, "enable all advertised extensions");
    Device device{api.get<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr"), handle};
    static const struct {
        bool instance_extension;
        const char *extension;
        bool instance_proc;
        const char *command;
    } commands[] = {
#include "vk_caps_685_commands.inc"
    };
    bool missing = false;
    for (const auto &row : commands) {
        const auto &extensions = row.instance_extension ? snapshot.instance_extensions :
            snapshot.device_extensions;
        if (!has_extension(extensions, row.extension)) continue;
        const auto fn = row.instance_proc ? api.gipa(api.instance, row.command) :
            device.gdp(handle, row.command);
        if (!fn) {
            std::fprintf(stderr, "%s advertises but does not resolve %s\n", row.extension, row.command);
            missing = true;
        }
    }
    require(!missing, "advertised extension dispatch");
    check_dedicated_buffer(device);
    check_image_format_list(device);
    check_volume_copy(device);
}

void check_features(Loader &api, VkPhysicalDevice physical, const vk_caps::Snapshot &snapshot)
{
    const auto create_device = api.get<PFN_vkCreateDevice>("vkCreateDevice");
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo create{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    create.queueCreateInfoCount = 1;
    create.pQueueCreateInfos = &queue_info;
    check_extension_dispatch(api, physical, snapshot, create);
    for (const char *name : {"vkGetPhysicalDeviceVideoCapabilitiesKHR",
                            "vkGetPhysicalDeviceVideoFormatPropertiesKHR"})
        require(api.gipa(api.instance, name) == nullptr, name);
    VkDevice rejected{};
    for (const char *name : {"VK_KHR_video_queue", "VK_KHR_video_encode_queue",
                            "VK_KHR_video_decode_queue"}) {
        create.enabledExtensionCount = 1;
        create.ppEnabledExtensionNames = &name;
        require(create_device(physical, &create, nullptr, &rejected) == VK_ERROR_EXTENSION_NOT_PRESENT &&
            !rejected, name);
    }
    create.enabledExtensionCount = 0;
    create.ppEnabledExtensionNames = nullptr;

    for (const auto version : {VK_API_VERSION_1_1, VK_API_VERSION_1_2}) {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = version;
        VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        info.pApplicationInfo = &app;
        VkInstance instance{};
        require(api.get<PFN_vkCreateInstance>("vkCreateInstance")(&info, nullptr, &instance) ==
            VK_ERROR_INCOMPATIBLE_DRIVER && !instance, "core 1.1/1.2 instance unavailable");
    }

    require(snapshot.props.apiVersion == VK_API_VERSION_1_0 &&
        !has_extension(snapshot.device_extensions, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME) &&
        !has_extension(snapshot.device_extensions, VK_KHR_8BIT_STORAGE_EXTENSION_NAME) &&
        !has_extension(snapshot.device_extensions, VK_KHR_16BIT_STORAGE_EXTENSION_NAME),
        "optional descriptor and narrow-storage capabilities withheld");
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    vk_caps::ExtendedFeatures absent;
    absent.append(query, absent.storage16, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES);
    absent.append(query, absent.storage8, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES);
    absent.append(query, absent.indexing, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES);
#define FEATURE(name)
#define LIMIT(name)
#define STORAGE16(name) absent.storage16.name = VK_TRUE;
#define STORAGE8(name) absent.storage8.name = VK_TRUE;
#define OSVGPU_DESCRIPTOR_INDEXING_FEATURE(name) absent.indexing.name = VK_TRUE;
#include "vk_caps_685_fields.inc"
#include "../src/um/vulkan/descriptor_indexing_features.inc"
#undef STORAGE16
#undef STORAGE8
#undef OSVGPU_DESCRIPTOR_INDEXING_FEATURE
    api.get<PFN_vkGetPhysicalDeviceFeatures2KHR>("vkGetPhysicalDeviceFeatures2KHR")(physical, &query);
#define STORAGE16(name) require(!absent.storage16.name, "16-bit storage " #name);
#define STORAGE8(name) require(!absent.storage8.name, "8-bit storage " #name);
#define OSVGPU_DESCRIPTOR_INDEXING_FEATURE(name) require(!absent.indexing.name, "descriptor indexing " #name);
#include "vk_caps_685_fields.inc"
#include "../src/um/vulkan/descriptor_indexing_features.inc"
#undef FEATURE
#undef LIMIT
#undef STORAGE16
#undef STORAGE8
#undef OSVGPU_DESCRIPTOR_INDEXING_FEATURE
    absent.storage16.storageBuffer16BitAccess = VK_TRUE;
    absent.storage8.storageBuffer8BitAccess = VK_TRUE;
    absent.indexing.runtimeDescriptorArray = VK_TRUE;
    VkBaseInStructure *unsupported[] = {
        reinterpret_cast<VkBaseInStructure *>(&absent.storage16),
        reinterpret_cast<VkBaseInStructure *>(&absent.storage8),
        reinterpret_cast<VkBaseInStructure *>(&absent.indexing)
    };
    for (auto *feature : unsupported) {
        feature->pNext = nullptr;
        create.pNext = feature;
        require(create_device(physical, &create, nullptr, &rejected) == VK_ERROR_FEATURE_NOT_PRESENT &&
            !rejected, "reject unsupported device feature");
    }

    const char *extensions[] = {
        VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME,
        VK_KHR_MAINTENANCE3_EXTENSION_NAME,
    };
    for (const auto name : extensions)
        require(has_extension(snapshot.device_extensions, name), name);
    require(snapshot.extended.timeline.timelineSemaphore && snapshot.extended.host_query_reset.hostQueryReset,
        "timeline semaphore and host query reset available");
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    timeline.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceHostQueryResetFeatures reset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES};
    reset.hostQueryReset = VK_TRUE;
    timeline.pNext = &reset;
    create.pNext = &timeline;
    create.enabledExtensionCount = static_cast<uint32_t>(std::size(extensions));
    create.ppEnabledExtensionNames = extensions;
    VkDevice handle{};
    require(create_device(physical, &create, nullptr, &handle) == VK_SUCCESS, "create feature device");
    Device device{api.get<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr"), handle};
    for (const char *name : {"vkSignalSemaphore", "vkResetQueryPool", "vkCreateVideoSessionKHR",
                            "vkCmdEncodeVideoKHR", "vkCmdDecodeVideoKHR"})
        require(device.gdp(handle, name) == nullptr, name);
    VkQueue queue{};
    device.get<PFN_vkGetDeviceQueue>("vkGetDeviceQueue")(handle, 0, 0, &queue);
    require(queue != VK_NULL_HANDLE, "graphics queue");
    check_timeline(device, queue);
    check_descriptor_arrays(device);
    check_host_query_reset(device, queue);
}
}
