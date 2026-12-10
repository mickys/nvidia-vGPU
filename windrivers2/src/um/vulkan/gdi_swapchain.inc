#include "present_tiled.hpp"
// SPDX-License-Identifier: MIT
#include <dwmapi.h>
#include "present_pixels.hpp"

struct osvgpu_gdi_swapchain {
    osvgpu_gdi_swapchain *next;
    VkSwapchainKHR handle;
    VkSurfaceKHR surface;
    uintptr_t surface_identity;
    HWND hwnd;
    VkAllocationCallbacks allocator;
    VkExtent2D extent;
    VkImage images[gdi_max_images];
    VkDeviceMemory memories[gdi_max_images];
    uint8_t *pixels;
    uint32_t count, cursor;
    bool retired;
};

// Protects the native-window reservation across instances. Whenever both
// locks are needed, take this mutex before taking an instance surface mutex.
static osvgpu_recursive_mutex gdi_window_mutex;
static constexpr wchar_t gdi_swapchain_property[] = L"org.osvgpu.vulkan.swapchain";

// Caller holds sync_lock.
static osvgpu_gdi_swapchain *find_gdi_swapchain(VkDevice device, VkSwapchainKHR handle)
{
    for (auto *chain = device->swapchains; chain; chain = chain->next)
        if (chain->handle == handle) return chain;
    return nullptr;
}

static VkSurfaceKHR_T *gdi_chain_surface(VkInstance instance, const osvgpu_gdi_swapchain &chain)
{
    auto *surface = find_gdi_surface(instance, chain.surface);
    return surface && surface->identity == chain.surface_identity ? surface : nullptr;
}

static void release_gdi_swapchain(VkDevice device, osvgpu_gdi_swapchain *chain)
{
    auto instance = device->physical->instance;
    {
        std::lock_guard<osvgpu_recursive_mutex> windows(gdi_window_mutex);
        std::lock_guard<osvgpu_recursive_mutex> surfaces(instance->wsi.mutex);
        auto *surface = gdi_chain_surface(instance, *chain);
        if (gdi_surface_live(surface) && GetPropW(surface->icd.hwnd, gdi_swapchain_property) ==
                reinterpret_cast<HANDLE>(chain->handle))
            RemovePropW(surface->icd.hwnd, gdi_swapchain_property);
    }
    for (uint32_t i = 0; i < chain->count; ++i) {
        if (chain->images[i]) {
            chain->images[i]->swapchain_owned = false;
            destroy_image(device, chain->images[i], nullptr);
        }
        free_memory(device, chain->memories[i], nullptr);
    }
    const auto allocator = chain->allocator;
    free_vulkan_array(chain->pixels, allocator);
    free_vulkan_object(chain, allocator);
}

static VKAPI_ATTR void VKAPI_CALL gdi_destroy_swapchain(VkDevice device,
    VkSwapchainKHR swapchain, const VkAllocationCallbacks *)
{
    osvgpu_gdi_swapchain *chain = nullptr;
    {
        discovery_lock_guard guard(device->sync_lock);
        auto **link = &device->swapchains;
        while (*link && (*link)->handle != swapchain) link = &(*link)->next;
        if (!*link) return;
        chain = *link;
        *link = chain->next;
    }
    release_gdi_swapchain(device, chain);
}

static void release_gdi_swapchains(VkDevice device)
{
    while (device->swapchains)
        gdi_destroy_swapchain(device, device->swapchains->handle, nullptr);
}

static VkResult initialize_gdi_images(VkDevice device, osvgpu_gdi_swapchain &chain,
    const VkSwapchainCreateInfoKHR &info, const VkAllocationCallbacks *allocator)
{
    chain.pixels = allocate_vulkan_array<uint8_t>(allocator,
        size_t{chain.extent.width} * chain.extent.height * 4);
    if (!chain.pixels) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = info.imageFormat;
    image_info.extent = {chain.extent.width, chain.extent.height, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = info.imageUsage;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    for (uint32_t i = 0; i < chain.count; ++i) {
        auto result = create_image(device, &image_info, allocator, &chain.images[i]);
        if (result != VK_SUCCESS) return result;
        const VkMemoryAllocateInfo memory_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            nullptr, chain.images[i]->size, 0};
        result = allocate_memory(device, &memory_info, allocator, &chain.memories[i]);
        if (result != VK_SUCCESS) return result;
        result = bind_image_memory(device, chain.images[i], chain.memories[i], 0);
        if (result != VK_SUCCESS) return result;
        chain.images[i]->swapchain_owned = true;
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL gdi_create_swapchain(VkDevice device,
    const VkSwapchainCreateInfoKHR *info, const VkAllocationCallbacks *allocator,
    VkSwapchainKHR *out)
{
    *out = VK_NULL_HANDLE;
    auto instance = device->physical->instance;
    VkExtent2D client{};
    uintptr_t identity = 0;
    HWND hwnd = nullptr;
    {
        discovery_lock_guard device_guard(device->sync_lock);
        std::lock_guard<osvgpu_recursive_mutex> windows(gdi_window_mutex);
        std::lock_guard<osvgpu_recursive_mutex> surfaces(instance->wsi.mutex);
        auto *surface = find_gdi_surface(instance, info->surface);
        if (info->oldSwapchain) {
            auto *old = find_gdi_swapchain(device, info->oldSwapchain);
            auto *old_surface = old ? gdi_chain_surface(instance, *old) : nullptr;
            if (!old || old->retired || !gdi_surface_live(old_surface) ||
                !gdi_surface_live(surface) || old->hwnd != surface->icd.hwnd)
                return VK_ERROR_INITIALIZATION_FAILED;
            old->retired = true;
            WakeAllConditionVariable(&device->sync_changed);
            if (gdi_surface_live(surface) && GetPropW(surface->icd.hwnd, gdi_swapchain_property) ==
                    reinterpret_cast<HANDLE>(old->handle))
                RemovePropW(surface->icd.hwnd, gdi_swapchain_property);
        }
        if (device->lost) return VK_ERROR_DEVICE_LOST;
        const auto result = gdi_window_extent(surface, client);
        if (result != VK_SUCCESS) return result;
        if (GetPropW(surface->icd.hwnd, gdi_swapchain_property))
            return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
        identity = surface->identity;
        hwnd = surface->icd.hwnd;
    }
    const auto bounds = graphics_max_extent(true);
    if (info->sType != VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR ||
        !skip_create_info_chain(info->pNext) || !valid_object_allocator(allocator) ||
        info->flags || info->imageFormat != VK_FORMAT_B8G8R8A8_UNORM ||
        info->imageColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ||
        info->imageArrayLayers != 1 || !info->imageUsage ||
        (info->imageUsage & ~gdi_supported_usage(device->physical)) ||
        info->imageSharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        info->preTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ||
        info->compositeAlpha != VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ||
        info->presentMode != VK_PRESENT_MODE_FIFO_KHR ||
        (info->clipped != VK_FALSE && info->clipped != VK_TRUE) ||
        info->minImageCount < gdi_min_images || info->minImageCount > gdi_max_images ||
        !client.width || !client.height || client.width > bounds.width || client.height > bounds.height ||
        info->imageExtent.width != client.width || info->imageExtent.height != client.height)
        return VK_ERROR_INITIALIZATION_FAILED;
    // EXCLUSIVE explicitly ignores the queue-family count and pointer.

    const auto handle = reinterpret_cast<VkSwapchainKHR>(gdi_identity());
    if (!handle) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (!allocator && device->allocator.pfnAllocation) allocator = &device->allocator;
    auto *chain = allocate_vulkan_object<osvgpu_gdi_swapchain>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!chain) return VK_ERROR_OUT_OF_HOST_MEMORY;
    chain->handle = handle;
    chain->surface = info->surface;
    chain->surface_identity = identity;
    chain->hwnd = hwnd;
    if (allocator) chain->allocator = *allocator;
    chain->extent = info->imageExtent;
    chain->count = info->minImageCount;
    auto result = initialize_gdi_images(device, *chain, *info, allocator);
    if (result == VK_SUCCESS) {
        discovery_lock_guard device_guard(device->sync_lock);
        std::lock_guard<osvgpu_recursive_mutex> windows(gdi_window_mutex);
        std::lock_guard<osvgpu_recursive_mutex> surfaces(instance->wsi.mutex);
        auto *surface = gdi_chain_surface(instance, *chain);
        if (device->lost) result = VK_ERROR_DEVICE_LOST;
        else if (gdi_window_extent(surface, client) != VK_SUCCESS) result = VK_ERROR_SURFACE_LOST_KHR;
        else if (client.width != chain->extent.width || client.height != chain->extent.height)
            result = VK_ERROR_INITIALIZATION_FAILED;
        else if (GetPropW(surface->icd.hwnd, gdi_swapchain_property))
            result = VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
        else if (!SetPropW(surface->icd.hwnd, gdi_swapchain_property,
                reinterpret_cast<HANDLE>(handle)))
            result = VK_ERROR_SURFACE_LOST_KHR;
        else {
            chain->next = device->swapchains;
            device->swapchains = chain;
            *out = handle;
            return VK_SUCCESS;
        }
    }
    release_gdi_swapchain(device, chain);
    switch (result) {
    case VK_ERROR_OUT_OF_HOST_MEMORY:
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
    case VK_ERROR_DEVICE_LOST:
    case VK_ERROR_SURFACE_LOST_KHR:
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR:
        return result;
    default:
        return VK_ERROR_INITIALIZATION_FAILED;
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL gdi_swapchain_images(VkDevice device,
    VkSwapchainKHR swapchain, uint32_t *count, VkImage *images)
{
    discovery_lock_guard guard(device->sync_lock);
    auto *chain = find_gdi_swapchain(device, swapchain);
    if (!chain) return VK_ERROR_UNKNOWN;
    if (!images) {
        *count = chain->count;
        return VK_SUCCESS;
    }
    *count = std::min(*count, chain->count);
    std::copy_n(chain->images, *count, images);
    return *count == chain->count ? VK_SUCCESS : VK_INCOMPLETE;
}

static VkResult gdi_image_extent_status(const osvgpu_gdi_swapchain &chain,
    VkExtent2D extent)
{
    return chain.extent.width == extent.width && chain.extent.height == extent.height
        ? VK_SUCCESS : VK_ERROR_OUT_OF_DATE_KHR;
}

static VKAPI_ATTR VkResult VKAPI_CALL gdi_acquire_image(VkDevice device,
    VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence,
    uint32_t *index)
{
    const uint64_t start = GetTickCount64();
    const uint64_t duration = timeout / 1000000 + (timeout % 1000000 != 0);
    discovery_lock_guard guard(device->sync_lock);
    const auto instance = device->physical->instance;
    for (;;) {
        if (device->lost) return VK_ERROR_DEVICE_LOST;
        auto *chain = find_gdi_swapchain(device, swapchain);
        if (!chain || chain->retired) return VK_ERROR_OUT_OF_DATE_KHR;
        VkExtent2D extent{};
        {
            std::lock_guard<osvgpu_recursive_mutex> surfaces(instance->wsi.mutex);
            const auto result = gdi_window_extent(gdi_chain_surface(instance, *chain), extent);
            if (result != VK_SUCCESS) return result;
        }
        const auto status = gdi_image_extent_status(*chain, extent);
        if (status == VK_ERROR_OUT_OF_DATE_KHR) return status;
        for (uint32_t i = 0; i < chain->count; ++i) {
            const uint32_t slot = (chain->cursor + i) % chain->count;
            if (chain->images[slot]->present_state != VkImage_T::swapchain_state::available) continue;
            auto *signal_semaphore = find_semaphore(device, semaphore);
            auto *signal_fence = find_fence(device, fence);
            if ((semaphore && (!signal_semaphore || signal_semaphore->signaled ||
                    signal_semaphore->timeline || signal_semaphore->reservation)) ||
                (fence && (!signal_fence || signal_fence->signaled || signal_fence->in_flight)))
                return VK_ERROR_UNKNOWN;
            chain->images[slot]->present_state = VkImage_T::swapchain_state::acquired;
            chain->cursor = (slot + 1) % chain->count;
            *index = slot;
            if (signal_semaphore) signal_semaphore->signaled = true;
            if (signal_fence) signal_fence->signaled = true;
            WakeAllConditionVariable(&device->sync_changed);
            return status;
        }
        if (!timeout) return VK_NOT_READY;
        const auto elapsed = GetTickCount64() - start;
        if (timeout != UINT64_MAX && elapsed >= duration) return VK_TIMEOUT;
        // Periodically recheck window state even if no queue completes.
        const DWORD wait = timeout == UINT64_MAX ? 16 :
            static_cast<DWORD>(std::min<uint64_t>(16, duration - elapsed));
        SleepConditionVariableSRW(&device->sync_changed, &device->sync_lock, wait, 0);
    }
}

static VkResult gdi_readback(VkDevice device, osvgpu_gdi_swapchain &chain, VkImage image)
{
    auto &backend = device->transfer->backend;
    auto &allocation = image->storage->allocation;
    D3DKMT_LOCK lock{};
    lock.hDevice = backend.device;
    lock.hAllocation = allocation;
    lock.Flags.ReadOnly = 1;
    lock.Flags.LockEntire = 1;
    if (transfer_calls().lock(&lock) != STATUS_SUCCESS) return VK_ERROR_DEVICE_LOST;
    if (lock.hAllocation) allocation = lock.hAllocation;
    const size_t bytes = size_t{chain.extent.width} * chain.extent.height * 4;
    // The opaque BGRA Vulkan attachment uses the existing hardware RGBA target.
    const bool packed = image->optimal_color_layout.count ?
        osvgpu_present_tiled_bgra(image->optimal_color_layout,
            static_cast<const uint8_t *>(lock.pData), static_cast<size_t>(image->size),
            chain.pixels, bytes, chain.extent.width, chain.extent.height) :
        osvgpu_pack_present_pixels(static_cast<const uint8_t *>(lock.pData),
        static_cast<size_t>(image->size), static_cast<size_t>(image->row_pitch),
        chain.pixels, bytes, chain.extent.width, chain.extent.height, false);
    if (packed && GetEnvironmentVariableW(L"OSVGPU_VULKAN_PRESENT_TRACE", nullptr, 0)) {
        uint32_t hash = 2166136261u;
        for (size_t offset = 0; offset < bytes; ++offset)
            hash = (hash ^ chain.pixels[offset]) * 16777619u;
        uint32_t first = 0, inset = 0;
        std::memcpy(&first, chain.pixels, sizeof(first));
        if (chain.extent.width > 4 && chain.extent.height > 3)
            std::memcpy(&inset, chain.pixels + (3 * chain.extent.width + 4) * 4, sizeof(inset));
        std::fprintf(stderr, "pre-blit allocation=%u pitch=%llu width=%u height=%u first=%08x inset=%08x fnv=%08x\n",
            static_cast<unsigned>(allocation), static_cast<unsigned long long>(image->row_pitch),
            chain.extent.width, chain.extent.height, first, inset, hash);
    }
    const D3DKMT_UNLOCK unlock{backend.device, 1, &allocation};
    const auto status = transfer_calls().unlock(&unlock);
    return packed && status == STATUS_SUCCESS ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

// Resolve the desktop output from the window. It can use a different
// adapter than the one that rendered the Vulkan image.
struct gdi_output_wait {
    gdi_output_wait *next;
    HMONITOR monitor;
    void *context;
    HRESULT (*refresh)(void *);
    HMODULE module;
};

static osvgpu_recursive_mutex gdi_output_wait_mutex;
static gdi_output_wait *gdi_output_waits;

static void finish_output_wait(gdi_output_wait *wait)
{
    std::lock_guard<osvgpu_recursive_mutex> guard(gdi_output_wait_mutex);
    auto **link = &gdi_output_waits;
    while (*link != wait) link = &(*link)->next;
    *link = wait->next;
    delete wait;
}

static bool reserve_output_wait(gdi_output_wait *wait)
{
    std::lock_guard<osvgpu_recursive_mutex> guard(gdi_output_wait_mutex);
    for (auto *pending = gdi_output_waits; pending; pending = pending->next)
        if (pending->monitor == wait->monitor) return false;
    wait->next = gdi_output_waits;
    gdi_output_waits = wait;
    return true;
}

static DWORD WINAPI wait_for_output_refresh(void *argument)
{
    auto *wait = static_cast<gdi_output_wait *>(argument);
    const auto result = wait->refresh(wait->context);
    const HMODULE module = wait->module;
    finish_output_wait(wait);
    FreeLibraryAndExitThread(module, static_cast<DWORD>(result));
}

static HRESULT bounded_output_refresh(HMONITOR monitor, void *context,
    HRESULT (*refresh)(void *), void (*cancel)(void *), DWORD budget = 250)
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&gdi_output_waits), &module)) {
        if (cancel) cancel(context);
        return E_OUTOFMEMORY;
    }
    auto *wait = new (std::nothrow) gdi_output_wait{nullptr, monitor, context, refresh, module};
    if (!wait || !reserve_output_wait(wait)) {
        delete wait;
        if (cancel) cancel(context);
        FreeLibrary(module);
        return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    }
    const HANDLE worker = CreateThread(nullptr, 0, wait_for_output_refresh, wait, 0, nullptr);
    if (!worker) {
        if (cancel) cancel(context);
        finish_output_wait(wait);
        FreeLibrary(module);
        return E_OUTOFMEMORY;
    }
    DWORD result = DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    if (WaitForSingleObject(worker, budget) == WAIT_OBJECT_0)
        GetExitCodeThread(worker, &result);
    CloseHandle(worker);
    return static_cast<HRESULT>(result);
}

[[maybe_unused]] static bool gdi_wait_for_vblank(HMONITOR monitor)
{
    IDXGIFactory1 *factory = nullptr;
    if (!monitor || FAILED(CreateDXGIFactory1(IID_IDXGIFactory1,
            reinterpret_cast<void **>(&factory))))
        return false;
    HRESULT result = DXGI_ERROR_NOT_FOUND;
    for (UINT adapter_index = 0; result == DXGI_ERROR_NOT_FOUND; ++adapter_index) {
        IDXGIAdapter1 *adapter = nullptr;
        if (FAILED(factory->EnumAdapters1(adapter_index, &adapter))) break;
        for (UINT output_index = 0; ; ++output_index) {
            IDXGIOutput *output = nullptr;
            if (FAILED(adapter->EnumOutputs(output_index, &output))) break;
            DXGI_OUTPUT_DESC desc{};
            const bool matches = SUCCEEDED(output->GetDesc(&desc)) &&
                desc.AttachedToDesktop && desc.Monitor == monitor;
            if (matches) {
                output->AddRef();
                result = bounded_output_refresh(monitor, output,
                    [](void *context) {
                        auto *target = static_cast<IDXGIOutput *>(context);
                        const HRESULT status = target->WaitForVBlank();
                        target->Release();
                        return status;
                    },
                    [](void *context) { static_cast<IDXGIOutput *>(context)->Release(); });
            }
            output->Release();
            if (matches) break;
        }
        adapter->Release();
    }
    factory->Release();
    osvgpu_icd_debug("present: DXGI monitor vblank wait", static_cast<unsigned long>(result));
    return result == S_OK;
}

#if defined(OSVGPU_WDDM_FIXTURE)
extern bool osvgpu_fixture_present_wait(HMONITOR);
extern void osvgpu_fixture_present_publish();
extern void osvgpu_fixture_layered_checkpoint(unsigned, HWND);
extern "C" HRESULT osvgpu_fixture_output_wait(uintptr_t monitor, HANDLE gate, DWORD budget)
{
    return bounded_output_refresh(reinterpret_cast<HMONITOR>(monitor), gate, [](void *context) -> HRESULT {
        return WaitForSingleObject(context, INFINITE) == WAIT_OBJECT_0 ? S_OK : E_FAIL;
    }, nullptr, budget);
}
#endif
#include "gdi_layered_publish.inc"

static VkResult gdi_present_image(VkDevice device, osvgpu_gdi_swapchain &chain, VkImage image)
{
    auto instance = device->physical->instance;
    HWND hwnd = nullptr;
    VkExtent2D client{};
    {
        std::lock_guard<osvgpu_recursive_mutex> surfaces(instance->wsi.mutex);
        auto *surface = gdi_chain_surface(instance, chain);
        const auto result = gdi_window_extent(surface, client);
        if (result != VK_SUCCESS) return result;
        hwnd = surface->icd.hwnd;
    }
    const auto extent_status = gdi_image_extent_status(chain, client);
    if (extent_status == VK_ERROR_OUT_OF_DATE_KHR) return extent_status;
    const auto readback = gdi_readback(device, chain, image);
    if (readback != VK_SUCCESS) return readback;

    const auto wait_refresh = [](HMONITOR monitor) {
        const bool trace = GetEnvironmentVariableW(L"OSVGPU_VULKAN_PRESENT_TRACE", nullptr, 0) != 0;
        LARGE_INTEGER before{}, after{}, frequency{};
        if (trace) QueryPerformanceCounter(&before);
#ifdef OSVGPU_WDDM_FIXTURE
        const bool ready = osvgpu_fixture_present_wait(monitor);
#else
        const bool ready = gdi_wait_for_vblank(monitor);
#endif
        if (trace && QueryPerformanceCounter(&after) && QueryPerformanceFrequency(&frequency))
            std::fprintf(stderr, "refresh-ready ok=%d qpc=%lld waited=%lld frequency=%lld\n",
                ready, after.QuadPart, after.QuadPart - before.QuadPart, frequency.QuadPart);
        return ready;
    };
    VkSurfaceKHR_T *surface = nullptr;
    {
        std::lock_guard<osvgpu_recursive_mutex> surfaces(instance->wsi.mutex);
        surface = gdi_chain_surface(instance, chain);
    }
    // Vulkan requires the surface to outlive its swapchains.
    const auto live = gdi_window_extent(surface, client);
    if (live != VK_SUCCESS) return live;
    if (gdi_image_extent_status(chain, client) != VK_SUCCESS)
        return VK_ERROR_OUT_OF_DATE_KHR;
    RECT outer{};
    DWORD layer_attributes = 0;
    const bool layered = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) &&
        !GetLayeredWindowAttributes(hwnd, nullptr, nullptr, &layer_attributes);
    DWORD window_process = 0;
    const DWORD window_thread = GetWindowThreadProcessId(hwnd, &window_process);
    const bool retained = layered && window_process == GetCurrentProcessId() &&
        GetWindowRect(hwnd, &outer) &&
        outer.right - outer.left == static_cast<LONG>(client.width) &&
        outer.bottom - outer.top == static_cast<LONG>(client.height);
    HDC dc = retained ? GetDC(nullptr) : nullptr;
    if (retained && !dc) return gdi_surface_live(surface) ? VK_ERROR_UNKNOWN : VK_ERROR_SURFACE_LOST_KHR;
    for (unsigned attempt = 0; !retained && attempt < 20; ++attempt) {
        dc = GetDCEx(hwnd, nullptr, DCX_CACHE | DCX_CLIPCHILDREN | DCX_CLIPSIBLINGS);
        if (!dc) return gdi_surface_live(surface) ? VK_ERROR_UNKNOWN : VK_ERROR_SURFACE_LOST_KHR;
        RECT clip{};
        const int kind = GetClipBox(dc, &clip);
        if (kind == SIMPLEREGION || kind == COMPLEXREGION) break;
        ReleaseDC(hwnd, dc);
        dc = nullptr;
        if (kind == ERROR) return gdi_surface_live(surface) ? VK_ERROR_UNKNOWN : VK_ERROR_SURFACE_LOST_KHR;
        Sleep(1);
    }
    // A fully clipped window has no pixels to update.
    if (!dc) {
        if (!wait_refresh(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)))
            return gdi_surface_live(surface) ? VK_ERROR_UNKNOWN : VK_ERROR_SURFACE_LOST_KHR;
        const VkResult status = gdi_window_extent(surface, client);
        return status == VK_SUCCESS ? gdi_image_extent_status(chain, client) : status;
    }
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(bitmap.bmiHeader);
    bitmap.bmiHeader.biWidth = chain.extent.width;
    bitmap.bmiHeader.biHeight = -static_cast<LONG>(chain.extent.height);
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    void *dib_pixels = nullptr;
    const auto dib = CreateDIBSection(dc, &bitmap, DIB_RGB_COLORS, &dib_pixels, nullptr, 0);
    const auto source = dib ? CreateCompatibleDC(dc) : nullptr;
    const auto previous = source ? SelectObject(source, dib) : nullptr;
    BOOL copied = FALSE;
    bool paced = false;
    VkExtent2D refreshed{};
    VkResult refreshed_status = VK_SUCCESS;
    if (previous && previous != HGDI_ERROR) {
        const size_t dib_bytes = size_t{chain.extent.width} * chain.extent.height * 4;
        std::memcpy(dib_pixels, chain.pixels, dib_bytes);
        const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        paced = wait_refresh(monitor);
        refreshed_status = gdi_window_extent(surface, refreshed);
        if (refreshed_status == VK_SUCCESS)
            refreshed_status = gdi_image_extent_status(chain, refreshed);
        if (paced && refreshed_status == VK_SUCCESS && retained) {
            refreshed_status = gdi_publish_layered(surface, window_thread, source, client, monitor);
            copied = refreshed_status == VK_SUCCESS;
        } else if (paced && refreshed_status == VK_SUCCESS) {
            gdi_trace_publication();
            if (!gdi_surface_live(surface)) refreshed_status = VK_ERROR_SURFACE_LOST_KHR;
            else if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != monitor)
                refreshed_status = VK_ERROR_OUT_OF_DATE_KHR;
            else copied = BitBlt(dc, 0, 0, client.width, client.height, source, 0, 0, SRCCOPY);
        }
        copied = GdiFlush() && copied;
        if (GetEnvironmentVariableW(L"OSVGPU_VULKAN_PRESENT_TRACE", nullptr, 0)) {
            DIBSECTION details{};
            GetObjectW(dib, sizeof(details), &details);
            RECT clip{};
            const int clip_kind = GetClipBox(dc, &clip);
            std::fprintf(stderr, "gdi-copy size=%ldx%ld bits=%u stride=%ld clip=%d:%ld,%ld,%ld,%ld "
                "source=%06lx/%06lx destination=%06lx/%06lx flushed=%d\n",
                details.dsBmih.biWidth, details.dsBmih.biHeight, details.dsBm.bmBitsPixel,
                details.dsBm.bmWidthBytes, clip_kind, clip.left, clip.top, clip.right, clip.bottom,
                GetPixel(source, 0, 0), GetPixel(source, 4, 3), GetPixel(dc, 0, 0), GetPixel(dc, 4, 3), copied);
        }
        SelectObject(source, previous);
    }
    if (source) DeleteDC(source);
    if (dib) DeleteObject(dib);
    ReleaseDC(retained ? nullptr : hwnd, dc);
    if (refreshed_status != VK_SUCCESS) return refreshed_status;
    if (!paced && previous && previous != HGDI_ERROR) return VK_ERROR_UNKNOWN;
    if (!copied) {
        osvgpu_icd_debug("present: GDI blit", GetLastError());
        return gdi_surface_live(surface) ? VK_ERROR_UNKNOWN : VK_ERROR_SURFACE_LOST_KHR;
    }
    // DWM retirement improves desktop capture, but admission was already
    // paced before publication even if composition is unavailable.
    DwmFlush();
    return gdi_surface_live(surface) ? extent_status : VK_ERROR_SURFACE_LOST_KHR;
}

static unsigned gdi_present_result_priority(VkResult result)
{
    switch (result) {
    case VK_ERROR_DEVICE_LOST: return 5;
    case VK_ERROR_UNKNOWN: return 4;
    case VK_ERROR_SURFACE_LOST_KHR: return 3;
    case VK_ERROR_OUT_OF_DATE_KHR: return 2;
    case VK_SUBOPTIMAL_KHR: return 1;
    default: return 0;
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL gdi_queue_present(VkQueue queue, const VkPresentInfoKHR *info)
{
    if (info->sType != VK_STRUCTURE_TYPE_PRESENT_INFO_KHR ||
        !skip_create_info_chain(info->pNext))
        return VK_ERROR_UNKNOWN;
    auto device = queue->owner;
    // Existing WDDM submit returns after GPU completion. Vulkan requires the
    // caller to serialize access to this queue, including presentation.
    {
        discovery_lock_guard guard(device->sync_lock);
        if (device->lost) {
            if (info->pResults)
                std::fill_n(info->pResults, info->swapchainCount, VK_ERROR_DEVICE_LOST);
            return VK_ERROR_DEVICE_LOST;
        }
        for (uint32_t i = 0; i < info->waitSemaphoreCount; ++i) {
            auto sem = find_semaphore(device, info->pWaitSemaphores[i]);
            if (!sem || !sem->signaled || sem->timeline || sem->reservation)
                return VK_ERROR_UNKNOWN;
        }
        for (uint32_t i = 0; i < info->swapchainCount; ++i) {
            auto *chain = find_gdi_swapchain(device, info->pSwapchains[i]);
            const uint32_t index = info->pImageIndices[i];
            if (!chain || index >= chain->count || chain->images[index]->present_state != VkImage_T::swapchain_state::acquired ||
                chain->images[index]->layout != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
                return VK_ERROR_UNKNOWN;
        }
        for (uint32_t i = 0; i < info->swapchainCount; ++i)
            find_gdi_swapchain(device, info->pSwapchains[i])->images[info->pImageIndices[i]]->
                present_state = VkImage_T::swapchain_state::presenting;
        // These waits are consumed even when a surface becomes out of date.
        for (uint32_t i = 0; i < info->waitSemaphoreCount; ++i)
            find_semaphore(device, info->pWaitSemaphores[i])->signaled = false;
    }

    VkResult overall = VK_SUCCESS;
    for (uint32_t i = 0; i < info->swapchainCount; ++i) {
        AcquireSRWLockExclusive(&device->sync_lock);
        auto *chain = find_gdi_swapchain(device, info->pSwapchains[i]);
        VkImage image = chain->images[info->pImageIndices[i]];
        ReleaseSRWLockExclusive(&device->sync_lock);
        const auto result = overall == VK_ERROR_DEVICE_LOST ? overall :
            gdi_present_image(device, *chain, image);
        AcquireSRWLockExclusive(&device->sync_lock);
        if (result == VK_ERROR_DEVICE_LOST) device->lost = true;
        image->present_state = VkImage_T::swapchain_state::available;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        if (info->pResults) info->pResults[i] = result;
        if (gdi_present_result_priority(result) > gdi_present_result_priority(overall))
            overall = result;
    }
    return overall;
}

#define GDI_PROC(vk_name, function) \
    if (!std::strcmp(name, #vk_name)) return reinterpret_cast<PFN_vkVoidFunction>(function)

static VKAPI_ATTR VkResult VKAPI_CALL gdi_acquire_image2(VkDevice device,
    const VkAcquireNextImageInfoKHR *info, uint32_t *index)
{
    if (info->deviceMask != 1) return VK_ERROR_INITIALIZATION_FAILED;
    return gdi_acquire_image(device, info->swapchain, info->timeout, info->semaphore, info->fence, index);
}

static VKAPI_ATTR VkResult VKAPI_CALL gdi_group_present_caps(VkDevice,
    VkDeviceGroupPresentCapabilitiesKHR *out)
{
    std::fill_n(out->presentMask, VK_MAX_DEVICE_GROUP_SIZE, 0u);
    out->presentMask[0] = 1;
    out->modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL gdi_group_surface_modes(VkDevice device, VkSurfaceKHR surface,
    VkDeviceGroupPresentModeFlagsKHR *modes)
{
    VkBool32 supported = VK_FALSE;
    const auto result = get_surface_support(device->physical, 0, surface, &supported);
    if (result != VK_SUCCESS) return result;
    if (!supported) return VK_ERROR_SURFACE_LOST_KHR;
    *modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

static PFN_vkVoidFunction gdi_swapchain_proc(VkInstance instance, const char *name)
{
    GDI_PROC(vkCreateSwapchainKHR, gdi_create_swapchain);
    GDI_PROC(vkDestroySwapchainKHR, gdi_destroy_swapchain);
    GDI_PROC(vkGetSwapchainImagesKHR, gdi_swapchain_images);
    GDI_PROC(vkAcquireNextImageKHR, gdi_acquire_image);
    GDI_PROC(vkQueuePresentKHR, gdi_queue_present);
    if (osvgpu_device_api_version >= VK_API_VERSION_1_1 &&
        instance->api_version >= VK_API_VERSION_1_1) {
        GDI_PROC(vkAcquireNextImage2KHR, gdi_acquire_image2);
        GDI_PROC(vkGetDeviceGroupPresentCapabilitiesKHR, gdi_group_present_caps);
        GDI_PROC(vkGetDeviceGroupSurfacePresentModesKHR, gdi_group_surface_modes);
    }
    return nullptr;
}
#undef GDI_PROC
