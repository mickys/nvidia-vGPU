// SPDX-License-Identifier: MIT
// VK_KHR_surface, VK_KHR_win32_surface and VK_EXT_headless_surface: surface
// lifetime and the support queries. Presentation is unsupported on every queue
// family: VK_KHR_swapchain is not advertised and the ICD has no presentable
// images or present path.
//
// The capability, format and present-mode queries are valid only for a surface
// the physical device supports (VUID-vkGetPhysicalDeviceSurface*-06211/06525),
// so no valid call exists yet. VK_KHR_surface still requires the commands to
// resolve; they report nothing until there is a present path to describe.
#ifdef _WIN32

static VKAPI_ATTR VkResult VKAPI_CALL create_win32_surface(VkInstance instance,
    const VkWin32SurfaceCreateInfoKHR *info, const VkAllocationCallbacks *allocator,
    VkSurfaceKHR *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!instance || !info ||
        info->sType != VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR || info->flags ||
        !info->hwnd || !IsWindow(info->hwnd) || !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkAllocationCallbacks *effective = allocator;
    if (!effective && instance->allocator.pfnAllocation) effective = &instance->allocator;
    auto *surface = allocate_vulkan_object<VkSurfaceKHR_T>(effective,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!surface) return VK_ERROR_OUT_OF_HOST_MEMORY;
    surface->icd.base.platform = VK_ICD_WSI_PLATFORM_WIN32;
    surface->icd.hinstance = info->hinstance;
    surface->icd.hwnd = info->hwnd;
    if (effective) surface->allocator = *effective;
    std::lock_guard<osvgpu_recursive_mutex> guard(instance->wsi.mutex);
    surface->next = instance->wsi.surfaces;
    instance->wsi.surfaces = surface;
    *out = surface;
    return VK_SUCCESS;
}

// A headless surface has no window. It lives in the same list as the Win32
// surfaces, so destroy_surface releases both kinds.
static VKAPI_ATTR VkResult VKAPI_CALL create_headless_surface(VkInstance instance,
    const VkHeadlessSurfaceCreateInfoEXT *info, const VkAllocationCallbacks *allocator,
    VkSurfaceKHR *out)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED_EXT;
    *out = VK_NULL_HANDLE;
    // No structure extends the create info: whatever is chained is skipped, and
    // only a chain that loops is refused.
    if (!instance || !info ||
        info->sType != VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT || info->flags ||
        walk_create_info_chain(info->pNext,
            [](const VkBaseInStructure &) { return VK_SUCCESS; }) != VK_SUCCESS ||
        !valid_object_allocator(allocator))
        return VK_ERROR_VALIDATION_FAILED_EXT;
    const VkAllocationCallbacks *effective = allocator;
    if (!effective && instance->allocator.pfnAllocation) effective = &instance->allocator;
    auto *surface = allocate_vulkan_object<VkSurfaceKHR_T>(effective,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!surface) return VK_ERROR_OUT_OF_HOST_MEMORY;
    surface->icd.base.platform = VK_ICD_WSI_PLATFORM_HEADLESS;
    if (effective) surface->allocator = *effective;
    std::lock_guard<osvgpu_recursive_mutex> guard(instance->wsi.mutex);
    surface->next = instance->wsi.surfaces;
    instance->wsi.surfaces = surface;
    *out = surface;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_surface(VkInstance instance, VkSurfaceKHR surface,
    const VkAllocationCallbacks *)
{
    if (!instance || !surface) return;
    {
        std::lock_guard<osvgpu_recursive_mutex> guard(instance->wsi.mutex);
        VkSurfaceKHR_T **link = &instance->wsi.surfaces;
        while (*link && *link != surface) link = &(*link)->next;
        if (!*link) return;
        *link = surface->next;
    }
    const VkAllocationCallbacks allocator = surface->allocator;
    free_vulkan_object(surface, allocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_support(VkPhysicalDevice physical,
    uint32_t family, VkSurfaceKHR surface, VkBool32 *supported)
{
    if (!supported) return VK_ERROR_INITIALIZATION_FAILED;
    *supported = VK_FALSE;
    if (!owns_physical(physical) || family) return VK_ERROR_INITIALIZATION_FAILED;
    VkInstance instance = physical->instance;
    std::lock_guard<osvgpu_recursive_mutex> guard(instance->wsi.mutex);
    for (VkSurfaceKHR_T *item = instance->wsi.surfaces; item; item = item->next)
        if (item == surface)
            // A headless surface has no window to lose.
            return item->icd.base.platform == VK_ICD_WSI_PLATFORM_HEADLESS ||
                IsWindow(item->icd.hwnd) ? VK_SUCCESS : VK_ERROR_SURFACE_LOST_KHR;
    return VK_ERROR_SURFACE_LOST_KHR;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL get_win32_presentation_support(VkPhysicalDevice,
    uint32_t)
{
    return VK_FALSE;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_capabilities(VkPhysicalDevice,
    VkSurfaceKHR, VkSurfaceCapabilitiesKHR *)
{
    return VK_ERROR_UNKNOWN; // no supported surface exists
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_formats(VkPhysicalDevice,
    VkSurfaceKHR, uint32_t *, VkSurfaceFormatKHR *)
{
    return VK_ERROR_UNKNOWN;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_present_modes(VkPhysicalDevice,
    VkSurfaceKHR, uint32_t *, VkPresentModeKHR *)
{
    return VK_ERROR_UNKNOWN;
}

#endif

#ifdef _WIN32
#define WSI_PROC(vk_name, function) \
    if (std::strcmp(name, #vk_name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(function)
#endif

static PFN_vkVoidFunction wsi_physical_device_proc(VkInstance instance, const char *name)
{
#ifdef _WIN32
    if (instance->wsi.surface_enabled) {
        WSI_PROC(vkGetPhysicalDeviceSurfaceSupportKHR, get_surface_support);
        WSI_PROC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, get_surface_capabilities);
        WSI_PROC(vkGetPhysicalDeviceSurfaceFormatsKHR, get_surface_formats);
        WSI_PROC(vkGetPhysicalDeviceSurfacePresentModesKHR, get_surface_present_modes);
    }
    if (instance->wsi.win32_surface_enabled)
        WSI_PROC(vkGetPhysicalDeviceWin32PresentationSupportKHR, get_win32_presentation_support);
#else
    (void)instance; (void)name;
#endif
    return nullptr;
}

static PFN_vkVoidFunction wsi_instance_proc(VkInstance instance, const char *name)
{
#ifdef _WIN32
    if (instance->wsi.surface_enabled)
        WSI_PROC(vkDestroySurfaceKHR, destroy_surface);
    if (instance->wsi.win32_surface_enabled)
        WSI_PROC(vkCreateWin32SurfaceKHR, create_win32_surface);
    if (instance->wsi.headless_surface_enabled)
        WSI_PROC(vkCreateHeadlessSurfaceEXT, create_headless_surface);
#undef WSI_PROC
#else
    (void)instance; (void)name;
#endif
    return nullptr;
}
