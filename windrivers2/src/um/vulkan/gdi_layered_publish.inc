// SPDX-License-Identifier: MIT
struct gdi_layered_request {
    gdi_layered_request *next;
    uintptr_t token;
    const VkSurfaceKHR_T *surface;
    HDC source;
    VkExtent2D extent;
    HMONITOR monitor;
    DWORD thread;
    HANDLE finished;
    VkResult result;
};

static osvgpu_recursive_mutex gdi_layered_mutex;
static gdi_layered_request *gdi_layered_requests;

static UINT gdi_layered_message()
{
    static const UINT message = RegisterWindowMessageW(L"org.osvgpu.vulkan.layered.publish");
    return message;
}

static void gdi_trace_publication()
{
#ifdef OSVGPU_WDDM_FIXTURE
    osvgpu_fixture_present_publish();
#endif
    if (!GetEnvironmentVariableW(L"OSVGPU_VULKAN_PRESENT_TRACE", nullptr, 0)) return;
    LARGE_INTEGER publication{};
    QueryPerformanceCounter(&publication);
    std::fprintf(stderr, "gdi-publish qpc=%lld\n", publication.QuadPart);
}

static VkResult gdi_update_layered(const gdi_layered_request &request)
{
    const HWND hwnd = request.surface->icd.hwnd;
    SIZE size{static_cast<LONG>(request.extent.width), static_cast<LONG>(request.extent.height)};
    POINT origin{};
    UPDATELAYEREDWINDOWINFO update{};
    update.cbSize = sizeof(update);
    update.psize = &size;
    update.hdcSrc = request.source;
    update.pptSrc = &origin;
    update.dwFlags = ULW_OPAQUE | ULW_EX_NORESIZE;
    if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != request.monitor)
        return gdi_surface_live(request.surface) ? VK_ERROR_OUT_OF_DATE_KHR : VK_ERROR_SURFACE_LOST_KHR;

    // Win32 only permits DestroyWindow on the owning thread. Once checked on
    // that thread, the generation stays valid through entry to the Win32 write.
#ifdef OSVGPU_WDDM_FIXTURE
    osvgpu_fixture_layered_checkpoint(2, hwnd);
#endif
    DWORD process = 0;
    if (GetWindowThreadProcessId(hwnd, &process) != GetCurrentThreadId() ||
        process != GetCurrentProcessId() || !gdi_surface_live(request.surface))
        return VK_ERROR_SURFACE_LOST_KHR;
    gdi_trace_publication();
#ifdef OSVGPU_WDDM_FIXTURE
    osvgpu_fixture_layered_checkpoint(3, hwnd);
#endif
    return UpdateLayeredWindowIndirect(hwnd, &update) && GdiFlush() ? VK_SUCCESS : VK_ERROR_UNKNOWN;
}

static LRESULT CALLBACK gdi_layered_hook(int code, WPARAM param, LPARAM data)
{
    if (code == HC_ACTION && param == PM_REMOVE) {
        auto &message = *reinterpret_cast<MSG *>(data);
        if (message.hwnd && message.message == gdi_layered_message() && message.lParam == 0) {
            std::lock_guard<osvgpu_recursive_mutex> guard(gdi_layered_mutex);
            for (auto *request = gdi_layered_requests; request; request = request->next) {
                if (request->token != message.wParam || request->thread != GetCurrentThreadId() ||
                    request->surface->icd.hwnd != message.hwnd)
                    continue;
                message.message = WM_NULL;
                request->result = gdi_update_layered(*request);
                SetEvent(request->finished);
                break;
            }
        }
    }
    return CallNextHookEx(nullptr, code, param, data);
}

static VkResult gdi_publish_layered(const VkSurfaceKHR_T *surface, DWORD thread,
    HDC source, VkExtent2D extent, HMONITOR monitor)
{
    gdi_layered_request request{nullptr, 0, surface, source, extent, monitor, thread,
        nullptr, VK_ERROR_UNKNOWN};
#ifdef OSVGPU_WDDM_FIXTURE
    osvgpu_fixture_layered_checkpoint(1, surface->icd.hwnd);
#endif
    if (thread == GetCurrentThreadId()) return gdi_update_layered(request);
    const UINT message = gdi_layered_message();
    if (!message) return VK_ERROR_UNKNOWN;
    request.token = gdi_identity();
    if (!request.token) return VK_ERROR_OUT_OF_HOST_MEMORY;
    request.finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!request.finished) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, gdi_layered_hook, nullptr, thread);
    if (hook) {
        {
            std::lock_guard<osvgpu_recursive_mutex> guard(gdi_layered_mutex);
            request.next = gdi_layered_requests;
            gdi_layered_requests = &request;
        }
        if (PostMessageW(surface->icd.hwnd, message, request.token, 0))
            WaitForSingleObject(request.finished, 250);
        {
            std::lock_guard<osvgpu_recursive_mutex> guard(gdi_layered_mutex);
            auto **link = &gdi_layered_requests;
            while (*link != &request) link = &(*link)->next;
            *link = request.next;
        }
        UnhookWindowsHookEx(hook);
    }
    CloseHandle(request.finished);
    return gdi_surface_live(surface) ? request.result : VK_ERROR_SURFACE_LOST_KHR;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VkResult osvgpu_fixture_layered_write(HWND hwnd, ATOM property, uintptr_t identity)
{
    VkSurfaceKHR_T surface{};
    surface.icd.hwnd = hwnd;
    surface.identity = identity;
    surface.window_property = property;
    return gdi_publish_layered(&surface, GetWindowThreadProcessId(hwnd, nullptr), nullptr,
        {1, 1}, MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
}
#endif
