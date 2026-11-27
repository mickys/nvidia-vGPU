// SPDX-License-Identifier: MIT
// Image object helpers. Included by osvgpu_vulkan_icd.cpp before
// vkCreateImage.

// The queue family list is ignored under exclusive sharing. Clear it before the
// profile check, which describes exclusive images only.
static VkImageCreateInfo normalized_image_create_info(const VkImageCreateInfo &info)
{
    VkImageCreateInfo out = info;
    if (out.sharingMode == VK_SHARING_MODE_EXCLUSIVE) {
        out.queueFamilyIndexCount = 0;
        out.pQueueFamilyIndices = nullptr;
    }
    return out;
}

// Called with sync_lock held. An image may be destroyed before its views; each
// view stays a valid handle until the application destroys it.
static void orphan_image_views(VkImage image)
{
    VkImageView view = image->views;
    image->views = nullptr;
    while (view) {
        VkImageView next = view->next;
        view->image = nullptr;
        view->next = nullptr;
        view = next;
    }
}
