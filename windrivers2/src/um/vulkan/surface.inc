// SPDX-License-Identifier: MIT
// Win32 and headless surface lifetime and capability queries.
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
#ifdef OSVGPU_GDI_PRESENT
    if (!skip_create_info_chain(info->pNext)) {
        free_vulkan_object(surface, surface->allocator);
        return VK_ERROR_UNKNOWN;
    }
    surface->identity = gdi_identity();
    wchar_t property[96]{};
    _snwprintf(property, sizeof(property) / sizeof(property[0]),
        L"org.osvgpu.vulkan.surface.%lu.%llu", GetCurrentProcessId(),
        static_cast<unsigned long long>(surface->identity));
    if (surface->identity) surface->window_property = GlobalAddAtomW(property);
    if (!surface->window_property || !SetPropW(info->hwnd,
            MAKEINTRESOURCEW(surface->window_property), reinterpret_cast<HANDLE>(surface->identity))) {
        if (surface->window_property) GlobalDeleteAtom(surface->window_property);
        free_vulkan_object(surface, surface->allocator);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
#endif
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
#ifdef OSVGPU_GDI_PRESENT
        if (gdi_surface_live(surface))
            RemovePropW(surface->icd.hwnd, MAKEINTRESOURCEW(surface->window_property));
        GlobalDeleteAtom(surface->window_property);
#endif
    }
    const VkAllocationCallbacks allocator = surface->allocator;
    free_vulkan_object(surface, allocator);
}

#ifdef OSVGPU_GDI_PRESENT
static VKAPI_ATTR VkBool32 VKAPI_CALL get_win32_presentation_support(VkPhysicalDevice physical, uint32_t family)
{
    return family == 0 && gdi_present_capable(physical);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_support(VkPhysicalDevice physical,
    uint32_t family, VkSurfaceKHR surface, VkBool32 *supported)
{
    auto instance = physical->instance;
    std::lock_guard<osvgpu_recursive_mutex> guard(instance->wsi.mutex);
    *supported = VK_FALSE;
    VkExtent2D extent{};
    const auto result = gdi_window_extent(find_gdi_surface(instance, surface), extent);
    if (result != VK_SUCCESS) return result;
    const auto limit = graphics_max_extent(true);
    *supported = get_win32_presentation_support(physical, family) &&
        extent.width <= limit.width && extent.height <= limit.height;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_capabilities(VkPhysicalDevice physical,
    VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *out)
{
    auto instance = physical->instance;
    std::lock_guard<osvgpu_recursive_mutex> guard(instance->wsi.mutex);
    VkExtent2D extent{};
    const auto result = gdi_window_extent(find_gdi_surface(instance, surface), extent);
    if (result != VK_SUCCESS) return result;
    *out = {};
    out->minImageCount = gdi_min_images;
    out->maxImageCount = gdi_max_images;
    out->currentExtent = out->minImageExtent = out->maxImageExtent = extent;
    out->maxImageArrayLayers = 1;
    out->supportedTransforms = out->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    out->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    out->supportedUsageFlags = gdi_supported_usage(physical);
    return VK_SUCCESS;
}

template <typename T>
static VkResult gdi_surface_value(VkPhysicalDevice physical, VkSurfaceKHR surface,
    uint32_t *count, T *out, T value)
{
    auto instance = physical->instance;
    std::lock_guard<osvgpu_recursive_mutex> guard(instance->wsi.mutex);
    if (!gdi_surface_live(find_gdi_surface(instance, surface))) return VK_ERROR_SURFACE_LOST_KHR;
    if (!out) {
        *count = 1;
        return VK_SUCCESS;
    }
    if (!*count) return VK_INCOMPLETE;
    *count = 1;
    *out = value;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_formats(VkPhysicalDevice physical,
    VkSurfaceKHR surface, uint32_t *count, VkSurfaceFormatKHR *out)
{
    return gdi_surface_value(physical, surface, count, out,
        VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR});
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_present_modes(VkPhysicalDevice physical,
    VkSurfaceKHR surface, uint32_t *count, VkPresentModeKHR *out)
{
    return gdi_surface_value(physical, surface, count, out, VK_PRESENT_MODE_FIFO_KHR);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_capabilities2(VkPhysicalDevice physical,
    const VkPhysicalDeviceSurfaceInfo2KHR *in, VkSurfaceCapabilities2KHR *out)
{
    return get_surface_capabilities(physical, in->surface, &out->surfaceCapabilities);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_surface_formats2(VkPhysicalDevice physical,
    const VkPhysicalDeviceSurfaceInfo2KHR *in, uint32_t *count, VkSurfaceFormat2KHR *out)
{
    VkSurfaceFormatKHR format{};
    const auto result = get_surface_formats(physical, in->surface, count, out ? &format : nullptr);
    if (result == VK_SUCCESS && out && *count) out[0].surfaceFormat = format;
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_present_rectangles(VkPhysicalDevice physical,
    VkSurfaceKHR surface, uint32_t *count, VkRect2D *out)
{
    VkSurfaceCapabilitiesKHR caps{};
    const auto result = get_surface_capabilities(physical, surface, &caps);
    if (result != VK_SUCCESS) return result;
    return gdi_surface_value(physical, surface, count, out, VkRect2D{{0, 0}, caps.currentExtent});
}

#else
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
#ifdef OSVGPU_GDI_PRESENT
    if (instance->wsi.surface_capabilities2_enabled) {
        WSI_PROC(vkGetPhysicalDeviceSurfaceCapabilities2KHR, get_surface_capabilities2);
        WSI_PROC(vkGetPhysicalDeviceSurfaceFormats2KHR, get_surface_formats2);
    }
    if (instance->wsi.surface_enabled && osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
            instance->api_version >= VK_API_VERSION_1_1) {
        WSI_PROC(vkGetPhysicalDevicePresentRectanglesKHR, get_present_rectangles);
    }
#endif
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
