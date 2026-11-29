// SPDX-License-Identifier: MIT
static std::atomic<uintptr_t> gdi_next_identity{1};

static uintptr_t gdi_identity()
{
    auto id = gdi_next_identity.load(std::memory_order_relaxed);
    while (id != UINTPTR_MAX)
        if (gdi_next_identity.compare_exchange_weak(id, id + 1, std::memory_order_relaxed))
            return id;
    return 0;
}

// Caller holds the instance's surface mutex. The property disappears when
// Windows destroys the HWND, including when its numeric value is later reused.
static VkSurfaceKHR_T *find_gdi_surface(VkInstance instance, VkSurfaceKHR surface)
{
    for (auto *item = instance->wsi.surfaces; item; item = item->next)
        if (item == surface) return item;
    return nullptr;
}

static bool gdi_surface_live(const VkSurfaceKHR_T *surface)
{
    return surface && GetPropW(surface->icd.hwnd,
        MAKEINTRESOURCEW(surface->window_property)) == reinterpret_cast<HANDLE>(surface->identity);
}

static VkResult gdi_window_extent(VkSurfaceKHR_T *surface, VkExtent2D &extent)
{
    RECT client{};
    if (!gdi_surface_live(surface) || !GetClientRect(surface->icd.hwnd, &client))
        return VK_ERROR_SURFACE_LOST_KHR;
    if (IsIconic(surface->icd.hwnd) || !client.right || !client.bottom) {
        extent = {};
    } else {
        extent = {static_cast<uint32_t>(client.right), static_cast<uint32_t>(client.bottom)};
    }
    return VK_SUCCESS;
}
