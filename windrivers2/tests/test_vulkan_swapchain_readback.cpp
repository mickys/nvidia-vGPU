// SPDX-License-Identifier: MIT
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <dwmapi.h>
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(test) do { if (!(test)) { \
    std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #test); std::exit(1); \
} } while (0)
#define VK(call) do { const VkResult result = (call); \
    if (result != VK_SUCCESS) std::fprintf(stderr, "%s returned %d\n", #call, result); \
    CHECK(result == VK_SUCCESS); \
} while (0)
#define INSTANCE(name) const auto name = reinterpret_cast<PFN_##name>( \
    vkGetInstanceProcAddr(instance, #name)); CHECK(name)
#define DEVICE(name) const auto name = reinterpret_cast<PFN_##name>( \
    vkGetDeviceProcAddr(device, #name)); CHECK(name)

static constexpr uint32_t width = 64, height = 32, bytes = width * height * 4;

static HWND make_window()
{
    const auto module = GetModuleHandleW(nullptr);
    WNDCLASSW klass{};
    klass.lpfnWndProc = DefWindowProcW;
    klass.hInstance = module;
    klass.lpszClassName = L"osvgpu_swapchain_readback";
    CHECK(RegisterClassW(&klass));
    const HWND window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST, klass.lpszClassName,
        L"Vulkan swapchain readback", WS_POPUP, 48, 48, width, height,
        nullptr, nullptr, module, nullptr);
    CHECK(window);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    return window;
}

static bool extension_found(const std::vector<VkExtensionProperties> &extensions, const char *name)
{
    for (const auto &item : extensions)
        if (std::strcmp(item.extensionName, name) == 0) return true;
    return false;
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    uint32_t count = 0;
    const char *const instance_extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME};
    VK(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> extensions(count);
    VK(vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()));
    for (const auto *name : instance_extensions) CHECK(extension_found(extensions, name));

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    instance_info.enabledExtensionCount = 3;
    instance_info.ppEnabledExtensionNames = instance_extensions;
    VkInstance instance;
    VK(vkCreateInstance(&instance_info, nullptr, &instance));
    VkPhysicalDevice physical;
    count = 1;
    VK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.apiVersion >= VK_API_VERSION_1_1 &&
        properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    const auto &limits = properties.limits;
    CHECK(limits.maxMemoryAllocationCount >= 1 && limits.maxImageDimension2D >= width &&
        limits.maxFramebufferWidth >= width && limits.maxFramebufferHeight >= height &&
        limits.maxFramebufferLayers >= 1 && limits.maxColorAttachments >= 1 &&
        (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
    VkQueueFamilyProperties family;
    count = 1;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    CHECK(count == 1 && family.queueCount && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));

    INSTANCE(vkCreateWin32SurfaceKHR);
    INSTANCE(vkDestroySurfaceKHR);
    INSTANCE(vkGetPhysicalDeviceWin32PresentationSupportKHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceSupportKHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceFormatsKHR);
    INSTANCE(vkGetPhysicalDeviceSurfacePresentModesKHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceCapabilities2KHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceFormats2KHR);
    INSTANCE(vkGetPhysicalDevicePresentRectanglesKHR);
    HWND window = make_window();
    VkWin32SurfaceCreateInfoKHR window_info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    window_info.hinstance = GetModuleHandleW(nullptr);
    window_info.hwnd = window;
    VkSurfaceKHR surface;
    VK(vkCreateWin32SurfaceKHR(instance, &window_info, nullptr, &surface));
    CHECK(vkGetPhysicalDeviceWin32PresentationSupportKHR(physical, 0));
    VkBool32 available = VK_FALSE;
    VK(vkGetPhysicalDeviceSurfaceSupportKHR(physical, 0, surface, &available));
    CHECK(available);
    VkSurfaceCapabilitiesKHR caps{};
    VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    CHECK(caps.currentExtent.width == width && caps.currentExtent.height == height &&
        caps.minImageExtent.width <= width && caps.minImageExtent.height <= height &&
        caps.maxImageExtent.width >= width && caps.maxImageExtent.height >= height &&
        caps.minImageCount >= 2 && caps.maxImageCount >= caps.minImageCount &&
        caps.maxImageArrayLayers >= 1 &&
        (caps.supportedTransforms & caps.currentTransform) &&
        (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR));
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    CHECK((caps.supportedUsageFlags & usage) == usage);
    VkPhysicalDeviceSurfaceInfo2KHR surface_info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR};
    surface_info.surface = surface;
    VkSurfaceCapabilities2KHR caps2{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR};
    VK(vkGetPhysicalDeviceSurfaceCapabilities2KHR(physical, &surface_info, &caps2));
    const auto &wrapped = caps2.surfaceCapabilities;
    CHECK(wrapped.minImageCount == caps.minImageCount && wrapped.maxImageCount == caps.maxImageCount &&
        wrapped.currentExtent.width == width && wrapped.currentExtent.height == height &&
        wrapped.minImageExtent.width == caps.minImageExtent.width &&
        wrapped.minImageExtent.height == caps.minImageExtent.height &&
        wrapped.maxImageExtent.width == caps.maxImageExtent.width &&
        wrapped.maxImageExtent.height == caps.maxImageExtent.height &&
        wrapped.supportedUsageFlags == caps.supportedUsageFlags &&
        wrapped.maxImageArrayLayers == caps.maxImageArrayLayers &&
        wrapped.supportedTransforms == caps.supportedTransforms &&
        wrapped.currentTransform == caps.currentTransform &&
        wrapped.supportedCompositeAlpha == caps.supportedCompositeAlpha);
    count = 0;
    VK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, nullptr));
    CHECK(count == 1);
    VkSurfaceFormatKHR format;
    VK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, &format));
    CHECK(count == 1 && format.format == VK_FORMAT_B8G8R8A8_UNORM &&
        format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
    count = 0;
    VK(vkGetPhysicalDeviceSurfaceFormats2KHR(physical, &surface_info, &count, nullptr));
    CHECK(count == 1);
    VkSurfaceFormat2KHR format2{VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR};
    VK(vkGetPhysicalDeviceSurfaceFormats2KHR(physical, &surface_info, &count, &format2));
    CHECK(count == 1 && format2.surfaceFormat.format == format.format &&
        format2.surfaceFormat.colorSpace == format.colorSpace);
    count = 0;
    VK(vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &count, nullptr));
    CHECK(count == 1);
    VkPresentModeKHR mode;
    VK(vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &count, &mode));
    CHECK(count == 1 && mode == VK_PRESENT_MODE_FIFO_KHR);

    count = 0;
    VK(vkGetPhysicalDevicePresentRectanglesKHR(physical, surface, &count, nullptr));
    CHECK(count == 1);
    VkRect2D rect;
    VK(vkGetPhysicalDevicePresentRectanglesKHR(physical, surface, &count, &rect));
    CHECK(count == 1 && rect.offset.x == 0 && rect.offset.y == 0 &&
        rect.extent.width == width && rect.extent.height == height);
    VkFormatProperties format_props;
    vkGetPhysicalDeviceFormatProperties(physical, format.format, &format_props);
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    CHECK((format_props.optimalTilingFeatures & needed) == needed);
    VkImageFormatProperties image_props;
    VK(vkGetPhysicalDeviceImageFormatProperties(physical, format.format, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL, usage, 0, &image_props));
    CHECK(image_props.maxExtent.width >= width && image_props.maxExtent.height >= height &&
        image_props.maxArrayLayers >= 1 && image_props.maxMipLevels >= 1 &&
        image_props.maxResourceSize >= bytes && (image_props.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    count = 0;
    VK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr));
    extensions.resize(count);
    VK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data()));
    const char *swapchain_name = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    CHECK(extension_found(extensions, swapchain_name));
    const float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceGroupDeviceCreateInfo group{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
    group.physicalDeviceCount = 1;
    group.pPhysicalDevices = &physical;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.pNext = &group;
    di.queueCreateInfoCount = di.enabledExtensionCount = 1;
    di.pQueueCreateInfos = &qi;
    di.ppEnabledExtensionNames = &swapchain_name;
    VkDevice device;
    VK(vkCreateDevice(physical, &di, nullptr, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);
    CHECK(queue);

    DEVICE(vkGetDeviceGroupPresentCapabilitiesKHR);
    DEVICE(vkGetDeviceGroupSurfacePresentModesKHR);
    DEVICE(vkCreateSwapchainKHR);
    DEVICE(vkDestroySwapchainKHR);
    DEVICE(vkGetSwapchainImagesKHR);
    DEVICE(vkAcquireNextImageKHR);
    DEVICE(vkAcquireNextImage2KHR);
    DEVICE(vkQueuePresentKHR);

    VkDeviceGroupPresentCapabilitiesKHR group_caps{VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_CAPABILITIES_KHR};
    VK(vkGetDeviceGroupPresentCapabilitiesKHR(device, &group_caps));
    CHECK(group_caps.presentMask[0] == 1);
    for (unsigned i = 1; i < VK_MAX_DEVICE_GROUP_SIZE; ++i) CHECK(group_caps.presentMask[i] == 0);
    VkDeviceGroupPresentModeFlagsKHR group_modes{};
    VK(vkGetDeviceGroupSurfacePresentModesKHR(device, surface, &group_modes));
    CHECK(group_caps.modes == VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR && group_modes == group_caps.modes);
    const VkDeviceGroupSwapchainCreateInfoKHR chain_group{
        VK_STRUCTURE_TYPE_DEVICE_GROUP_SWAPCHAIN_CREATE_INFO_KHR, nullptr, group_modes};
    VkSwapchainCreateInfoKHR chain_info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    chain_info.pNext = &chain_group;
    chain_info.surface = surface;
    chain_info.minImageCount = caps.minImageCount;
    chain_info.imageFormat = format.format;
    chain_info.imageColorSpace = format.colorSpace;
    chain_info.imageExtent = caps.currentExtent;
    chain_info.imageArrayLayers = 1;
    chain_info.imageUsage = usage;
    chain_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    chain_info.preTransform = caps.currentTransform;
    chain_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    chain_info.presentMode = mode;
    VkSwapchainKHR chain;
    VK(vkCreateSwapchainKHR(device, &chain_info, nullptr, &chain));
    count = 0;
    VK(vkGetSwapchainImagesKHR(device, chain, &count, nullptr));
    CHECK(count >= caps.minImageCount && count <= caps.maxImageCount);
    std::vector<VkImage> images(count);
    VK(vkGetSwapchainImagesKHR(device, chain, &count, images.data()));
    CHECK(count == images.size() && images[0] && images[1] && images[0] != images[1]);

    const VkAttachmentDescription attachment{0, format.format, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    const VkSubpassDependency dependency{0, VK_SUBPASS_EXTERNAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    const VkRenderPassCreateInfo rp_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0,
        1, &attachment, 1, &subpass, 1, &dependency};
    VkRenderPass pass;
    VK(vkCreateRenderPass(device, &rp_info, nullptr, &pass));
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = bytes * 2;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer readback;
    VK(vkCreateBuffer(device, &buffer_info, nullptr, &readback));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, readback, &requirements);
    VkPhysicalDeviceMemoryProperties memory_props;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_props);
    const VkMemoryPropertyFlags coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = 0;
    for (; type < memory_props.memoryTypeCount; ++type)
        if ((requirements.memoryTypeBits & (1u << type)) &&
            (memory_props.memoryTypes[type].propertyFlags & coherent) == coherent) break;
    CHECK(type < memory_props.memoryTypeCount && requirements.size >= buffer_info.size);
    const uint32_t heap = memory_props.memoryTypes[type].heapIndex;
    CHECK(heap < memory_props.memoryHeapCount && memory_props.memoryHeaps[heap].size >= requirements.size);
    const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, requirements.size, type};
    VkDeviceMemory memory;
    VK(vkAllocateMemory(device, &ai, nullptr, &memory));
    VK(vkBindBufferMemory(device, readback, memory, 0));
    void *map;
    VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &map));

    const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool;
    VK(vkCreateCommandPool(device, &pool_info, nullptr, &pool));
    VkCommandBuffer commands[2];
    const VkCommandBufferAllocateInfo cb_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
        pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
    VK(vkAllocateCommandBuffers(device, &cb_info, commands));
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    VK(vkCreateFence(device, &fence_info, nullptr, &fence));
    const VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore rendered[2];
    for (auto &item : rendered) VK(vkCreateSemaphore(device, &semaphore_info, nullptr, &item));
    constexpr uint64_t timeout = 5000000000ull;
    const float colours[2][4] = {{1, 0, 0, 1}, {0, 0, 1, 1}};
    const uint8_t expected[2][4] = {{0, 0, 255, 255}, {255, 0, 0, 255}};
    const COLORREF visible[2] = {RGB(255, 0, 0), RGB(0, 0, 255)};
    for (uint32_t frame = 0; frame < 2; ++frame) {
        uint32_t index = UINT32_MAX;
        if (!frame) VK(vkAcquireNextImageKHR(device, chain, timeout, VK_NULL_HANDLE, fence, &index));
        else {
            const VkAcquireNextImageInfoKHR acquire{VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
                nullptr, chain, timeout, VK_NULL_HANDLE, fence, 1};
            VK(vkAcquireNextImage2KHR(device, &acquire, &index));
        }
        CHECK(index < images.size() && images[index]);
        VK(vkWaitForFences(device, 1, &fence, VK_TRUE, timeout));
        VK(vkResetFences(device, 1, &fence));
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = images[index];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format.format;
        view_info.subresourceRange = range;
        VkImageView view;
        VK(vkCreateImageView(device, &view_info, nullptr, &view));
        const VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            nullptr, 0, pass, 1, &view, width, height, 1};
        VkFramebuffer fb;
        VK(vkCreateFramebuffer(device, &fb_info, nullptr, &fb));
        VkCommandBuffer cmd = commands[frame];
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd, &begin));
        VkClearValue clear{};
        std::memcpy(clear.color.float32, colours[frame], sizeof(colours[frame]));
        const VkRenderPassBeginInfo pass_begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            nullptr, pass, fb, {{0,0},{width,height}}, 1, &clear};
        vkCmdBeginRenderPass(cmd, &pass_begin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(cmd);
        VkBufferImageCopy region{};
        region.bufferOffset = frame * bytes;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {width, height, 1};
        vkCmdCopyImageToBuffer(cmd, images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &region);
        const VkImageMemoryBarrier present_layout{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_READ_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, images[index], range};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, nullptr, 0, nullptr, 1, &present_layout);
        const VkMemoryBarrier visible_to_host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &visible_to_host, 0, nullptr, 0, nullptr);
        VK(vkEndCommandBuffer(cmd));
        const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1,
            &cmd, 1, &rendered[frame]};
        VK(vkQueueSubmit(queue, 1, &submit, fence));
        VK(vkWaitForFences(device, 1, &fence, VK_TRUE, timeout));
        VK(vkResetFences(device, 1, &fence));
        const auto *pixels = static_cast<const uint8_t *>(map) + frame * bytes;
        for (uint32_t off = 0; off < bytes; off += 4) {
            if (!std::memcmp(pixels + off, expected[frame], 4)) continue;
            std::fprintf(stderr, "Copy mismatch: frame=%u byte=%u got=%u,%u,%u,%u\n",
                frame, off, pixels[off], pixels[off+1], pixels[off+2], pixels[off+3]);
            return 1;
        }
        std::printf("PRE_PRESENT_READBACK frame=%u pixels=%u PASS\n", frame, width * height);
        const uint32_t device_mask = 1;
        const VkDeviceGroupPresentInfoKHR present_group{VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_INFO_KHR,
            nullptr, 1, &device_mask, VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR};
        VkResult frame_result{};
        const VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, &present_group, 1, &rendered[frame],
            1, &chain, &index, &frame_result};
        VK(vkQueuePresentKHR(queue, &present));
        CHECK(frame_result == VK_SUCCESS);
        const HRESULT flush = DwmFlush();
        std::printf("Desktop composition flush=0x%08lx\n", static_cast<unsigned long>(flush));
        POINT screen{static_cast<LONG>(width / 2), static_cast<LONG>(height / 2)};
        CHECK(ClientToScreen(window, &screen));
        HDC desktop = GetDC(nullptr);
        CHECK(desktop);
        HDC capture = CreateCompatibleDC(desktop);
        HBITMAP bitmap = CreateCompatibleBitmap(desktop, 1, 1);
        CHECK(capture && bitmap);
        const auto previous = SelectObject(capture, bitmap);
        CHECK(previous && previous != HGDI_ERROR);
        COLORREF color = CLR_INVALID;
        for (unsigned attempt = 0; attempt < 40; ++attempt) {
            CHECK(BitBlt(capture, 0, 0, 1, 1, desktop, screen.x, screen.y, SRCCOPY | CAPTUREBLT));
            color = GetPixel(capture, 0, 0);
            if (color == visible[frame] && WindowFromPoint(screen) == window) break;
            Sleep(25);
        }
        const bool owned = WindowFromPoint(screen) == window;
        SelectObject(capture, previous);
        DeleteObject(bitmap);
        DeleteDC(capture);
        ReleaseDC(nullptr, desktop);
        std::printf("PRESENT_HWND frame=%u color=0x%06lx want=0x%06lx owned=%d\n",
            frame, color, visible[frame], owned);
        CHECK(color == visible[frame] && owned);
        std::printf("PRESENT_HWND frame=%u color=0x%06lx PASS\n", frame, color);
        vkDestroyFramebuffer(device, fb, nullptr);
        vkDestroyImageView(device, view, nullptr);
    }
    VK(vkDeviceWaitIdle(device));
    for (auto item : rendered) vkDestroySemaphore(device, item, nullptr);
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    vkUnmapMemory(device, memory);
    vkDestroyBuffer(device, readback, nullptr);
    vkFreeMemory(device, memory, nullptr);
    vkDestroySwapchainKHR(device, chain, nullptr);
    // The original window reservation must be gone after destruction.
    VK(vkCreateSwapchainKHR(device, &chain_info, nullptr, &chain));
    vkDestroySwapchainKHR(device, chain, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroySurfaceKHR(instance, surface, nullptr);
    CHECK(DestroyWindow(window));
    vkDestroyInstance(instance, nullptr);
    std::puts("WSI_SWAPCHAIN_READBACK=PASS");
}
