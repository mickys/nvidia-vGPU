// SPDX-License-Identifier: MIT
// VK_KHR_synchronization2 as the production device offers it: enabling rules,
// name lookup, submit rules, and what the feature changes in 1.0 commands.
// Much of this is invalid usage, so it is checked here and not natively.
// Included by test_vulkan_barrier2.cpp.

constexpr const char *extension_command = "VK_KHR_synchronization2";

const char *const sync2_names[] = {"vkCmdPipelineBarrier2KHR", "vkCmdSetEvent2KHR",
    "vkCmdResetEvent2KHR", "vkCmdWaitEvents2KHR", "vkCmdWriteTimestamp2KHR",
    "vkQueueSubmit2KHR"};

struct Sync2Request {
    Device::Request request;
    VkPhysicalDeviceSynchronization2Features feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
    // extension: enable it. feature_value: chain the feature with this value.
    Sync2Request(bool extension, bool feature_value, bool marker = false,
        bool properties2 = true)
    {
        if (extension)
            request.extensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
        if (marker) request.extensions.push_back(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
        request.extensions.push_back(VK_KHR_MAINTENANCE_1_EXTENSION_NAME);
        if (feature_value) {
            feature.synchronization2 = VK_TRUE;
            request.chain = &feature;
        }
        request.properties2 = properties2;
        Device::request = &request;
    }
};

#define EXTENSION_FUNCTION(device, name) \
    cast<PFN_##name>(cast<PFN_vkGetDeviceProcAddr>( \
        gipa((device).instance, "vkGetDeviceProcAddr"))((device).handle, #name))

void extension_enabling()
{
    const struct {
        profile kind;
        bool extension, feature, properties2;
        VkResult result;
    } cases[] = {
        {profile::graphics, true, true, true, VK_SUCCESS},
        {profile::graphics, true, false, true, VK_SUCCESS},
        {profile::graphics, false, false, true, VK_SUCCESS},
        {profile::graphics, false, true, true, VK_ERROR_FEATURE_NOT_PRESENT},
        // Offered with graphics only.
        {profile::compute, true, true, true, VK_ERROR_EXTENSION_NOT_PRESENT},
        {profile::transfer, true, false, true, VK_ERROR_EXTENSION_NOT_PRESENT},
        // It depends on VK_KHR_get_physical_device_properties2.
        {profile::graphics, true, false, false, VK_ERROR_EXTENSION_NOT_PRESENT},
    };
    for (const auto &item : cases) {
        Sync2Request wanted(item.extension, item.feature, false, item.properties2);
        Device device(item.kind);
        Device::request = nullptr;
        CHECK(extension_command, wanted.request.result == item.result);
        if (wanted.request.result != VK_SUCCESS) continue;
        const auto gdpa = cast<PFN_vkGetDeviceProcAddr>(
            gipa(device.instance, "vkGetDeviceProcAddr"));
        for (const char *name : sync2_names)
            CHECK(extension_command, !!gdpa(device.handle, name) == item.extension);
        CHECK(extension_command, !gdpa(device.handle, "vkCmdWriteBufferMarker2AMD"));
        for (const char *name : {"vkCmdPipelineBarrier2", "vkQueueSubmit2",
                "vkCmdSetEvent2", "vkCmdResetEvent2", "vkCmdWaitEvents2",
                "vkCmdWriteTimestamp2"})
            CHECK(extension_command, !gdpa(device.handle, name) &&
                !gipa(device.instance, name));
    }
    Sync2Request wanted(true, true, true);
    Device device(profile::graphics);
    Device::request = nullptr;
    NEED(wanted.request.result == VK_SUCCESS);
    CHECK(marker2_command, EXTENSION_FUNCTION(device, vkCmdWriteBufferMarker2AMD) != nullptr);
}

// What the feature adds to 1.0 commands, and what needs only the extension.
void extension_core_commands()
{
    for (const int variant : {0, 1, 2}) { // none, extension, extension and feature
        Sync2Request wanted(variant > 0, variant > 1);
        Device device(profile::graphics);
        Device::request = nullptr;
        NEED(wanted.request.result == VK_SUCCESS);
        // VK_PIPELINE_STAGE_NONE in vkCmdPipelineBarrier and vkCmdSetEvent.
        VkCommandBuffer cb = device.begin();
        device.CmdPipelineBarrier(cb, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
            nullptr, 0, nullptr);
        CHECK(extension_command, (device.EndCommandBuffer(cb) == VK_SUCCESS) ==
            (variant == 2));
        device.release(cb);
        const auto create_event = EXTENSION_FUNCTION(device, vkCreateEvent);
        const auto destroy_event = EXTENSION_FUNCTION(device, vkDestroyEvent);
        VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
        VkEvent event = VK_NULL_HANDLE;
        NEED(create_event(device.handle, &info, nullptr, &event) == VK_SUCCESS);
        cb = device.begin();
        EXTENSION_FUNCTION(device, vkCmdSetEvent)(cb, event, 0);
        CHECK(extension_command, (device.EndCommandBuffer(cb) == VK_SUCCESS) ==
            (variant == 2));
        device.release(cb);
        destroy_event(device.handle, event, nullptr);
        // A wait stage of zero at submit.
        const auto create_semaphore = EXTENSION_FUNCTION(device, vkCreateSemaphore);
        const auto destroy_semaphore = EXTENSION_FUNCTION(device, vkDestroySemaphore);
        VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore = VK_NULL_HANDLE;
        NEED(create_semaphore(device.handle, &semaphore_info, nullptr, &semaphore) ==
            VK_SUCCESS);
        VkSubmitInfo signal{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        signal.signalSemaphoreCount = 1;
        signal.pSignalSemaphores = &semaphore;
        NEED(device.QueueSubmit(device.queue, 1, &signal, VK_NULL_HANDLE) == VK_SUCCESS);
        const VkPipelineStageFlags none = 0;
        VkSubmitInfo wait{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        wait.waitSemaphoreCount = 1;
        wait.pWaitSemaphores = &semaphore;
        wait.pWaitDstStageMask = &none;
        CHECK(extension_command, (device.QueueSubmit(device.queue, 1, &wait,
            VK_NULL_HANDLE) == VK_SUCCESS) == (variant == 2));
        destroy_semaphore(device.handle, semaphore, nullptr);
        // The device-only event comes with the extension.
        info.flags = VK_EVENT_CREATE_DEVICE_ONLY_BIT;
        event = VK_NULL_HANDLE;
        const VkResult created = create_event(device.handle, &info, nullptr, &event);
        CHECK(extension_command, (created == VK_SUCCESS) == (variant > 0));
        if (created == VK_SUCCESS) destroy_event(device.handle, event, nullptr);
    }
}

// vkQueueSubmit2KHR, vkCmdWriteTimestamp2KHR and vkCmdWriteBufferMarker2AMD
// through the names vkGetDeviceProcAddr resolves.
void extension_submit_rules()
{
    Sync2Request wanted(true, true, true);
    Device device(profile::graphics);
    Device::request = nullptr;
    NEED(wanted.request.result == VK_SUCCESS);
    const auto submit2 = EXTENSION_FUNCTION(device, vkQueueSubmit2KHR);
    Buffer source = device.buffer(), target = device.buffer();
    std::memset(source.data, 0x3c, 4096);
    VkCommandBuffer cb = device.begin();
    const VkBufferCopy whole{0, 0, 4096};
    device.CmdCopyBuffer(cb, source.handle, target.handle, 1, &whole);
    NEED(device.EndCommandBuffer(cb) == VK_SUCCESS);
    VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    command.commandBuffer = cb;
    VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    info.commandBufferInfoCount = 1;
    info.pCommandBufferInfos = &command;
    for (const uint32_t mask : {0u, 1u, 2u, 3u}) {
        command.deviceMask = mask;
        std::memset(target.data, 0, 4096);
        CHECK("vkQueueSubmit2KHR", (submit2(device.queue, 1, &info, VK_NULL_HANDLE) ==
            VK_SUCCESS) == (mask <= 1));
        fixture::drain();
        CHECK("vkQueueSubmit2KHR", (target.data[4095] == 0x3c) == (mask <= 1));
    }
    command.deviceMask = 0;
    info.flags = VK_SUBMIT_PROTECTED_BIT;
    CHECK("vkQueueSubmit2KHR", submit2(device.queue, 1, &info, VK_NULL_HANDLE) !=
        VK_SUCCESS);
    info.flags = 0;
    // Any stage may be a semaphore's scope; unknown bits may not.
    const auto create_semaphore = EXTENSION_FUNCTION(device, vkCreateSemaphore);
    const auto destroy_semaphore = EXTENSION_FUNCTION(device, vkDestroySemaphore);
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    NEED(create_semaphore(device.handle, &semaphore_info, nullptr, &semaphore) ==
        VK_SUCCESS);
    VkSemaphoreSubmitInfo scope{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    scope.semaphore = semaphore;
    scope.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    VkSubmitInfo2 signal{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    signal.signalSemaphoreInfoCount = 1;
    signal.pSignalSemaphoreInfos = &scope;
    CHECK("vkQueueSubmit2KHR", submit2(device.queue, 1, &signal, VK_NULL_HANDLE) ==
        VK_SUCCESS);
    VkSubmitInfo2 wait{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    wait.waitSemaphoreInfoCount = 1;
    wait.pWaitSemaphoreInfos = &scope;
    scope.stageMask = UINT64_C(1) << 62;
    CHECK("vkQueueSubmit2KHR", submit2(device.queue, 1, &wait, VK_NULL_HANDLE) !=
        VK_SUCCESS);
    scope.stageMask = VK_PIPELINE_STAGE_2_NONE;
    CHECK("vkQueueSubmit2KHR", submit2(device.queue, 1, &wait, VK_NULL_HANDLE) ==
        VK_SUCCESS);
    // A second wait has nothing to consume.
    CHECK("vkQueueSubmit2KHR", submit2(device.queue, 1, &wait, VK_NULL_HANDLE) !=
        VK_SUCCESS);
    destroy_semaphore(device.handle, semaphore, nullptr);
    // No timestamp can be written on this family.
    VkCommandBuffer stamp = device.begin();
    EXTENSION_FUNCTION(device, vkCmdWriteTimestamp2KHR)(stamp,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_NULL_HANDLE, 0);
    CHECK("vkCmdWriteTimestamp2KHR", device.EndCommandBuffer(stamp) != VK_SUCCESS);
    device.release(stamp);
    const auto marker = EXTENSION_FUNCTION(device, vkCmdWriteBufferMarker2AMD);
    for (const VkPipelineStageFlags2 stages : {VK_PIPELINE_STAGE_2_NONE,
            VK_PIPELINE_STAGE_2_COPY_BIT,
            VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT,
            VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_HOST_BIT}) {
        VkCommandBuffer marked = device.begin();
        marker(marked, stages, target.handle, 0, 7);
        CHECK(marker2_command, (device.EndCommandBuffer(marked) == VK_SUCCESS) ==
            !(stages & (stages - 1)));
        device.release(marked);
    }
    device.release(cb);
    device.destroy(source);
    device.destroy(target);
}

// A render pass that names ATTACHMENT_OPTIMAL records only where the feature
// gives the name a meaning.
void extension_render_pass_layouts()
{
    for (const bool feature : {false, true}) {
        Sync2Request wanted(true, feature);
        Device device(profile::draw);
        Device::request = nullptr;
        NEED(wanted.request.result == VK_SUCCESS);
        VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image_info.imageType = VK_IMAGE_TYPE_2D;
        image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
        image_info.extent = {64, 64, 1};
        image_info.mipLevels = image_info.arrayLayers = 1;
        image_info.samples = VK_SAMPLE_COUNT_1_BIT;
        image_info.tiling = VK_IMAGE_TILING_LINEAR;
        image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImage image = VK_NULL_HANDLE;
        NEED(device.CreateImage(device.handle, &image_info, nullptr, &image) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        device.GetImageMemoryRequirements(device.handle, image, &requirements);
        const VkDeviceMemory memory = device.memory_for(requirements);
        NEED(device.BindImageMemory(device.handle, image, memory, 0) == VK_SUCCESS);
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = image_info.format;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        NEED(EXTENSION_FUNCTION(device, vkCreateImageView)(device.handle, &view_info,
            nullptr, &view) == VK_SUCCESS);
        VkAttachmentDescription attachment{};
        attachment.format = image_info.format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        pass_info.attachmentCount = 1;
        pass_info.pAttachments = &attachment;
        pass_info.subpassCount = 1;
        pass_info.pSubpasses = &subpass;
        VkRenderPass pass = VK_NULL_HANDLE;
        NEED(EXTENSION_FUNCTION(device, vkCreateRenderPass)(device.handle, &pass_info,
            nullptr, &pass) == VK_SUCCESS);
        VkFramebufferCreateInfo framebuffer_info{
            VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        framebuffer_info.renderPass = pass;
        framebuffer_info.attachmentCount = 1;
        framebuffer_info.pAttachments = &view;
        framebuffer_info.width = framebuffer_info.height = 64;
        framebuffer_info.layers = 1;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        NEED(EXTENSION_FUNCTION(device, vkCreateFramebuffer)(device.handle,
            &framebuffer_info, nullptr, &framebuffer) == VK_SUCCESS);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = pass;
        begin.framebuffer = framebuffer;
        begin.renderArea.extent = {64, 64};
        const VkClearValue clear{};
        begin.clearValueCount = 1;
        begin.pClearValues = &clear;
        VkCommandBuffer cb = device.begin();
        EXTENSION_FUNCTION(device, vkCmdBeginRenderPass)(cb, &begin,
            VK_SUBPASS_CONTENTS_INLINE);
        EXTENSION_FUNCTION(device, vkCmdEndRenderPass)(cb);
        CHECK(extension_command, (device.EndCommandBuffer(cb) == VK_SUCCESS) == feature);
        device.release(cb);
        EXTENSION_FUNCTION(device, vkDestroyFramebuffer)(device.handle, framebuffer, nullptr);
        EXTENSION_FUNCTION(device, vkDestroyRenderPass)(device.handle, pass, nullptr);
        EXTENSION_FUNCTION(device, vkDestroyImageView)(device.handle, view, nullptr);
        device.DestroyImage(device.handle, image, nullptr);
        device.FreeMemory(device.handle, memory, nullptr);
    }
}

void extension_rules()
{
    extension_enabling();
    extension_core_commands();
    extension_submit_rules();
    extension_render_pass_layouts();
}
