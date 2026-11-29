// SPDX-License-Identifier: MIT
// Instance state for the window-system extensions (see surface.inc).
#pragma once

#ifdef _WIN32
struct VkSurfaceKHR_T {
    // The loader-visible layout stays first. A headless surface uses only the
    // base member, whose platform says which kind of surface this is.
    VkIcdSurfaceWin32 icd;
    VkSurfaceKHR_T *next;
    VkAllocationCallbacks allocator;
#ifdef OSVGPU_GDI_PRESENT
    uintptr_t identity;
    ATOM window_property;
#endif
};
#endif

struct osvgpu_wsi_state {
    bool surface_enabled;
    bool win32_surface_enabled;
    bool headless_surface_enabled;
#ifdef OSVGPU_GDI_PRESENT
    bool surface_capabilities2_enabled;
#endif
#ifdef _WIN32
    osvgpu_recursive_mutex mutex; // guards the surface list
    VkSurfaceKHR_T *surfaces;
#endif
};
