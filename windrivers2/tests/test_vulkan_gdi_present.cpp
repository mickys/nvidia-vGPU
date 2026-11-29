// SPDX-License-Identifier: MIT
// Native: test_vulkan_gdi_present.exe <vulkan-1.dll> with VK_DRIVER_FILES set.
// Offline: link the fixture ICD and model only the validated clear and lock.
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include "vulkan_present_window.hpp"
#include <dwmapi.h>
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "vulkan_unsupported_checks.hpp"

#ifdef OSVGPU_TEST_GDI_PRESENT
#include "vulkan_image_fake_kmt.hpp"
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); std::exit(1); \
} } while (0)
#define VK_CHECK(call) do { const auto result = (call); if (result != VK_SUCCESS) { \
    std::fprintf(stderr, "FAIL line %d: %s returned %d\n", __LINE__, #call, result); std::exit(1); \
} } while (0)
#define INSTANCE(name) const auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); CHECK(name)
#define DEVICE(name) const auto name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); CHECK(name)

static constexpr uint32_t width = 33, height = 19;

static unsigned paints, erases;
static bool seed_client = true;
static constexpr COLORREF seed_color = RGB(37, 59, 83);

static bool owns_client_area(HWND window, POINT &origin)
{
    if (!IsWindowVisible(window) || IsIconic(window) || !ClientToScreen(window, &origin))
        return false;
    const POINT points[] = {origin, {origin.x + static_cast<LONG>(width) - 1, origin.y},
        {origin.x, origin.y + static_cast<LONG>(height) - 1}, {origin.x + static_cast<LONG>(width) - 1, origin.y + static_cast<LONG>(height) - 1},
        {origin.x + static_cast<LONG>(width) / 2, origin.y + static_cast<LONG>(height) / 2}};
    for (const auto point : points)
        if (WindowFromPoint(point) != window) return false;
    return true;
}

static void service_window(DWORD wait_ms)
{
    MsgWaitForMultipleObjectsEx(0, nullptr, wait_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&message);
}

struct present_capture {
    HDC dc;
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    void *bits{};

    explicit present_capture(HDC screen) : dc(CreateCompatibleDC(screen))
    {
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(format.bmiHeader);
        format.bmiHeader.biWidth = width;
        format.bmiHeader.biHeight = -static_cast<LONG>(height);
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        format.bmiHeader.biCompression = BI_RGB;
        bitmap = CreateDIBSection(screen, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dc && bitmap) previous = SelectObject(dc, bitmap);
    }
    ~present_capture()
    {
        if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }

    bool copy_from(HDC source, int x, int y, DWORD operation)
    {
        return source && previous && previous != HGDI_ERROR &&
            BitBlt(dc, 0, 0, width, height, source, x, y, operation) && GdiFlush();
    }

    COLORREF pixel(unsigned x, unsigned y) const
    {
        if (!bits) return CLR_INVALID;
        const auto *p = static_cast<const uint8_t *>(bits) + (y * width + x) * 4;
        return RGB(p[2], p[1], p[0]);
    }

    template <typename Expected>
    bool matches(Expected expected) const
    {
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                if (pixel(x, y) != expected(x, y)) return false;
        return true;
    }
};

static void capture_probe(HWND window, const char *phase)
{
    POINT origin{};
    const bool owned = owns_client_area(window, origin);
    DWORD session = 0, owner = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    const HWND hit = WindowFromPoint(origin);
    GetWindowThreadProcessId(hit, &owner);
    char station[64]{}, desktop[64]{}, input[64]{}, hit_class[64]{};
    const HDESK input_desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (input_desktop) {
        GetUserObjectInformationA(input_desktop, UOI_NAME, input, sizeof(input), nullptr);
        CloseDesktop(input_desktop);
    }
    GetUserObjectInformationA(GetProcessWindowStation(), UOI_NAME, station, sizeof(station), nullptr);
    GetUserObjectInformationA(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktop, sizeof(desktop), nullptr);
    GetClassNameA(hit, hit_class, sizeof(hit_class));
    BOOL composed = FALSE;
    const HRESULT dwm = DwmIsCompositionEnabled(&composed);
    const BOOL pending = GetUpdateRect(window, nullptr, FALSE);
    const auto window_dc = GetDC(window);
    const auto screen_dc = GetDC(nullptr);
    present_capture client(screen_dc), screen(screen_dc), printed(screen_dc);
    const bool client_ok = client.copy_from(window_dc, 0, 0, SRCCOPY);
    const bool screen_ok = screen.copy_from(screen_dc, origin.x, origin.y, SRCCOPY | CAPTUREBLT);
    PatBlt(printed.dc, 0, 0, width, height, WHITENESS);
    const BOOL print_ok = PrintWindow(window, printed.dc, PW_CLIENTONLY) && GdiFlush();
    const auto sample = [](const present_capture &capture, bool ok, int x, int y) {
        return static_cast<unsigned long>(ok ? capture.pixel(x, y) : CLR_INVALID);
    };
    std::printf("%s session=%lu console=%lu station=%s desktop=%s visible=%d iconic=%d owned=%d "
        "at=%ld,%ld hit=%p hit_class=%s hit_pid=%lu composition=%d hr=%08lx update=%d input=%s "
        "paints=%u erases=%u window=%06lx/%06lx screen=%06lx/%06lx print=%06lx/%06lx\n",
        phase, session, WTSGetActiveConsoleSessionId(), station, desktop, IsWindowVisible(window),
        IsIconic(window), owned, origin.x, origin.y, static_cast<void *>(hit), hit_class, owner,
        composed, static_cast<unsigned long>(dwm), pending, input, paints, erases,
        sample(client, client_ok, 0, 0), sample(client, client_ok, 4, 3),
        sample(screen, screen_ok, 0, 0), sample(screen, screen_ok, 4, 3),
        sample(printed, print_ok, 0, 0), sample(printed, print_ok, 4, 3));
    std::fflush(stdout);
    ReleaseDC(nullptr, screen_dc);
    ReleaseDC(window, window_dc);
}

static LRESULT CALLBACK present_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_ERASEBKGND) { ++erases; return 1; }
    if (message == WM_PAINT) {
        ++paints;
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        if (dc && seed_client) {
            SetDCBrushColor(dc, seed_color);
            FillRect(dc, &paint.rcPaint, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            GdiFlush();
        }
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        const HDC dc = GetDC(window);
        const BOOL copied = dc && BitBlt(reinterpret_cast<HDC>(wparam), 0, 0, width, height,
            dc, 0, 0, SRCCOPY) && GdiFlush();
        if (dc) ReleaseDC(window, dc);
        return copied;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

#ifdef OSVGPU_TEST_GDI_PRESENT
namespace osvgpu_fake_kmt {
static unsigned clears, readbacks;
static NTSTATUS APIENTRY present_render(D3DKMT_RENDER *args)
{
    if (args->CommandLength != sizeof(osvgpu_wddm_spirv_indexed_pass))
        return render(args);
    osvgpu_wddm_spirv_indexed_pass packet{};
    std::memcpy(&packet, command_buffer, sizeof(packet));
    const auto &draw = packet.pass.draw;
    const auto &rect = draw.state.scissor;
    const auto handle = allocation_list[0].hAllocation;
    const auto layout = osvgpu_wddm_rgba8_attachment_layout(width, height);
    if (draw.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        draw.operation != OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK ||
        draw.state.vertex_count || args->AllocationCount != 1 ||
        !allocation_list[0].WriteOperation || !handle || handle >= max_allocations ||
        allocations[handle].bytes != layout.bytes ||
        rect[0] < 0 || rect[1] < 0 || rect[0] >= rect[2] || rect[1] >= rect[3] ||
        rect[2] > static_cast<int>(width) || rect[3] > static_cast<int>(height))
        return STATUS_INVALID_PARAMETER;
    uint8_t rgba[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        float component;
        std::memcpy(&component, &packet.pass.rgba[i], sizeof(component));
        if (component != 0.0f && component != 1.0f) return STATUS_INVALID_PARAMETER;
        rgba[i] = component == 1.0f ? 255 : 0;
    }
    for (int y = rect[1]; y < rect[3]; ++y)
        for (int x = rect[0]; x < rect[2]; ++x)
            std::memcpy(allocations[handle].backing + y * layout.pitch + x * 4, rgba, 4);
    ++clears;
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = sizeof(allocation_list) / sizeof(allocation_list[0]);
    return STATUS_SUCCESS;
}

static HWND revoke_window;
static ATOM revoke_identity;
static bool identity_revoked;

static NTSTATUS APIENTRY present_lock(D3DKMT_LOCK *args)
{
    const auto handle = args->hAllocation;
    if (!args->Flags.ReadOnly || !args->Flags.LockEntire ||
        !handle || handle >= max_allocations || !allocations[handle].backing)
        return STATUS_INVALID_PARAMETER;
    ++readbacks;
    args->pData = allocations[handle].backing;
    if (revoke_window) {
        identity_revoked = RemovePropW(revoke_window, MAKEINTRESOURCEW(revoke_identity)) != nullptr;
        revoke_window = nullptr;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY present_unlock(const D3DKMT_UNLOCK *args)
{
    return args->NumAllocations == 1 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}
}

static int CALLBACK count_client_property(HWND, LPWSTR, HANDLE, ULONG_PTR value)
{
    ++*reinterpret_cast<unsigned *>(value);
    return 1;
}

static unsigned client_property_count(HWND window)
{
    unsigned count = 0;
    EnumPropsExW(window, count_client_property, reinterpret_cast<ULONG_PTR>(&count));
    return count;
}
#endif

struct frame_work {
    PFN_vkQueueSubmit submit;
    PFN_vkQueuePresentKHR present;
    VkQueue queue;
    const VkSubmitInfo *submission;
    const VkPresentInfoKHR *presentation;
    VkFence fence;
    VkResult submitted = VK_NOT_READY;
    VkResult presented = VK_NOT_READY;
    LARGE_INTEGER present_start{}, present_end{};
#ifdef OSVGPU_TEST_GDI_PRESENT
    bool cycle_control = false;
    VkResult cycle_result = VK_NOT_READY;
#endif
};

static DWORD WINAPI submit_and_present(void *argument)
{
    auto &work = *static_cast<frame_work *>(argument);
    work.submitted = work.submit(work.queue, 1, work.submission, work.fence);
    if (work.submitted == VK_SUCCESS) {
#ifdef OSVGPU_TEST_GDI_PRESENT
        if (work.cycle_control) {
            VkBaseInStructure loop{VK_STRUCTURE_TYPE_MAX_ENUM, nullptr};
            loop.pNext = &loop;
            auto invalid = *work.presentation;
            invalid.pNext = &loop;
            work.cycle_result = work.present(work.queue, &invalid);
            if (work.cycle_result != VK_ERROR_UNKNOWN) return 0;
        }
#endif
        QueryPerformanceCounter(&work.present_start);
        work.presented = work.present(work.queue, work.presentation);
        QueryPerformanceCounter(&work.present_end);
    }
    return 0;
}

#if defined(OSVGPU_TEST_GDI_PRESENT) && defined(OSVGPU_INTERNAL_VULKAN_GDI_PRESENT)
extern "C" HRESULT osvgpu_fixture_output_wait(uintptr_t, HANDLE, DWORD);
extern "C" VkResult osvgpu_fixture_layered_write(HWND, ATOM, uintptr_t);
static HANDLE refresh_pulses;
static unsigned refresh_sequence, published_count, published_sequence[2];
static unsigned revoke_at;
static ATOM revoke_atom;
static DWORD checkpoint_thread;
static unsigned writes_attempted;

bool osvgpu_fixture_present_wait(HMONITOR)
{
    if (!refresh_pulses) {
        Sleep(17);
        return true;
    }
    if (WaitForSingleObject(refresh_pulses, 100) != WAIT_OBJECT_0) return false;
    ++refresh_sequence;
    return true;
}

void osvgpu_fixture_present_publish()
{
    if (refresh_pulses && published_count < 2)
        published_sequence[published_count++] = refresh_sequence;
}

void osvgpu_fixture_layered_checkpoint(unsigned stage, HWND window)
{
    if (stage == 3) {
        ++writes_attempted;
        return;
    }
    if (revoke_at != stage) return;
    checkpoint_thread = GetCurrentThreadId();
    CHECK(RemovePropW(window, MAKEINTRESOURCEW(revoke_atom)));
}

static void check_output_waits()
{
    const HANDLE stalled = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE ready = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    CHECK(stalled && ready);
    CHECK(osvgpu_fixture_output_wait(1, stalled, 25) == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
    CHECK(osvgpu_fixture_output_wait(1, ready, 250) == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
    CHECK(osvgpu_fixture_output_wait(2, ready, 250) == S_OK);
    CHECK(SetEvent(stalled));
    HRESULT resumed = DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    for (unsigned retry = 0; retry < 100 && resumed != S_OK; ++retry) {
        Sleep(2);
        resumed = osvgpu_fixture_output_wait(1, ready, 250);
    }
    CHECK(resumed == S_OK);
    CloseHandle(ready);
    CloseHandle(stalled);
    std::puts("PASS independent outputs, stalled output recovers");
}

static void check_layered_generations(HWND window)
{
    revoke_atom = GlobalAddAtomW(L"osvgpu.fixture.generation");
    CHECK(revoke_atom);
    const DWORD owner = GetCurrentThreadId();
    for (unsigned phase = 0; phase <= 2; ++phase) {
        revoke_at = phase;
        checkpoint_thread = 0;
        if (phase) CHECK(SetPropW(window, MAKEINTRESOURCEW(revoke_atom), reinterpret_cast<HANDLE>(1)));
        VkResult status = VK_NOT_READY;
        const auto invoke = [](void *arg) -> DWORD {
            auto &call = *static_cast<std::pair<HWND, VkResult *> *>(arg);
            *call.second = osvgpu_fixture_layered_write(call.first, revoke_atom, 1);
            return 0;
        };
        std::pair<HWND, VkResult *> call{window, &status};
        const HANDLE worker = CreateThread(nullptr, 0, invoke, &call, 0, nullptr);
        CHECK(worker);
        while (WaitForSingleObject(worker, 0) == WAIT_TIMEOUT) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 5, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            MSG message{};
            while (PeekMessageW(&message, window, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        }
        CloseHandle(worker);
        CHECK(status == VK_ERROR_SURFACE_LOST_KHR && writes_attempted == 0);
        if (phase) CHECK(checkpoint_thread && ((checkpoint_thread == owner) == (phase == 2)));
    }
    GlobalDeleteAtom(revoke_atom);
    revoke_at = 0;
    std::puts("PASS generation revoked before scheduling, at scheduling and on owner before write");
}
#endif

#ifdef OSVGPU_TEST_GDI_PRESENT
static void *VKAPI_CALL reject_allocation(void *, size_t, size_t, VkSystemAllocationScope)
{
    return nullptr;
}

static void *VKAPI_CALL reject_reallocation(void *, void *, size_t, size_t, VkSystemAllocationScope)
{
    return nullptr;
}

static void VKAPI_CALL ignore_free(void *, void *) {}

template <typename Change>
static void reject_swapchain(PFN_vkCreateSwapchainKHR create, VkDevice device,
    VkSwapchainCreateInfoKHR info, Change change)
{
    change(info);
    VkSwapchainKHR bad{};
    CHECK(create(device, &info, nullptr, &bad) == VK_ERROR_INITIALIZATION_FAILED);
}
#endif

int main(int argc, char **argv)
{
    PFN_vkGetInstanceProcAddr gipa = nullptr;
#ifdef OSVGPU_TEST_GDI_PRESENT
    SetEnvironmentVariableW(L"OSVGPU_VULKAN_PRESENT_TRACE", L"1");
    gipa = vk_icdGetInstanceProcAddr;
    osvgpu_fake_kmt::graphics_capable = true;
#else
    CHECK(argc == 2 || (argc == 3 && !std::strcmp(argv[1], "--unsupported-direct")));
    const auto loader = LoadLibraryA(argv[argc - 1]);
    CHECK(loader);
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(loader, argc == 3 ? "vk_icdGetInstanceProcAddr" : "vkGetInstanceProcAddr")));
#endif
    CHECK(gipa);
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    CHECK(create_instance);
    const char *instance_extensions[] = {
        VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkApplicationInfo application{};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &application;
    instance_info.enabledExtensionCount = sizeof(instance_extensions) / sizeof(instance_extensions[0]);
    instance_info.ppEnabledExtensionNames = instance_extensions;
#ifdef OSVGPU_TEST_GDI_PRESENT
    if (argc == 2 && !std::strcmp(argv[1], "--dependencies")) {
        const osvgpu_vulkan_discovery_backend discovery{nullptr, osvgpu_fake_kmt::adapter_at,
            osvgpu_fake_kmt::probe, nullptr};
        const char *names[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME, VK_KHR_BIND_MEMORY_2_EXTENSION_NAME,
            VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME, VK_EXT_TOOLING_INFO_EXTENSION_NAME,
            VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME,
            VK_EXT_PRIVATE_DATA_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
            VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_MAINTENANCE3_EXTENSION_NAME,
#ifdef OSVGPU_RECORDING_FIXTURE
            VK_KHR_MAINTENANCE_2_EXTENSION_NAME, VK_KHR_MULTIVIEW_EXTENSION_NAME,
            VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME,
            VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
            VK_KHR_MAINTENANCE_5_EXTENSION_NAME, VK_KHR_MAINTENANCE_6_EXTENSION_NAME,
#endif
#if defined(OSVGPU_DYNAMIC_STATE_FIXTURE) || defined(OSVGPU_RECORDING_FIXTURE)
            VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME,
#endif
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
            VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME,
            VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
#endif
            VK_KHR_SWAPCHAIN_EXTENSION_NAME};
#ifdef OSVGPU_RECORDING_FIXTURE
        constexpr unsigned profiles = 8;
#else
        constexpr unsigned profiles = 4;
#endif
        for (unsigned mask = 0; mask < profiles; ++mask) {
            const bool core = (mask & 4) != 0;
            application.apiVersion = core ? VK_API_VERSION_1_4 : VK_API_VERSION_1_0;
            const char *requested[2];
            instance_info.enabledExtensionCount = 0;
            if (mask & 1) requested[instance_info.enabledExtensionCount++] =
                VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
            if (mask & 2) requested[instance_info.enabledExtensionCount++] = VK_KHR_SURFACE_EXTENSION_NAME;
            instance_info.ppEnabledExtensionNames = requested;
            VkInstance instance{};
            VK_CHECK(create_instance(&instance_info, nullptr, &instance));
            osvgpu_vulkan_set_discovery_backend(instance, &discovery);
            INSTANCE(vkEnumeratePhysicalDevices);
            INSTANCE(vkEnumerateDeviceExtensionProperties);
            INSTANCE(vkCreateDevice);
            INSTANCE(vkDestroyInstance);
            INSTANCE(vkGetDeviceProcAddr);
            VkPhysicalDevice adapter{};
            uint32_t size = 1;
            VK_CHECK(vkEnumeratePhysicalDevices(instance, &size, &adapter));
            CHECK(size == 1);
            VK_CHECK(vkEnumerateDeviceExtensionProperties(adapter, nullptr, &size, nullptr));
            std::vector<VkExtensionProperties> extensions(size);
            uint32_t short_size = size - 1;
            CHECK(vkEnumerateDeviceExtensionProperties(adapter, nullptr, &short_size, extensions.data()) ==
                VK_INCOMPLETE && short_size == size - 1);
            VK_CHECK(vkEnumerateDeviceExtensionProperties(adapter, nullptr, &size, extensions.data()));
            unsigned expected_count = 0;
            for (const char *name : names) {
                bool expected = true;
                const bool query = core || (mask & 1);
                const auto named = [name](const char *other) { return !std::strcmp(name, other); };
                std::vector<const char *> device_names{name};
                if (!std::strcmp(name, VK_EXT_PRIVATE_DATA_EXTENSION_NAME) ||
                    !std::strcmp(name, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME) ||
                    !std::strncmp(name, "VK_EXT_extended_dynamic_state", 29))
                    expected = query;
                if (named(VK_KHR_MAINTENANCE3_EXTENSION_NAME)) expected = query;
#ifdef OSVGPU_RECORDING_FIXTURE
                if (named(VK_KHR_MULTIVIEW_EXTENSION_NAME) ||
                    named(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) expected = query;
                if (named(VK_KHR_MAINTENANCE_5_EXTENSION_NAME) ||
                    named(VK_KHR_MAINTENANCE_6_EXTENSION_NAME)) expected = core;
                if (named(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME) ||
                    named(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME) ||
                    named(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME)) {
                    expected = query;
                    if (!core && named(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME))
                        device_names.push_back(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);
                    if (!core && !named(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME))
                        device_names.push_back(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
                    if (!core) {
                        device_names.push_back(VK_KHR_MULTIVIEW_EXTENSION_NAME);
                        device_names.push_back(VK_KHR_MAINTENANCE_2_EXTENSION_NAME);
                    }
                }
#endif
                if (!std::strcmp(name, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
#ifdef OSVGPU_INTERNAL_VULKAN_GDI_PRESENT
                    expected = (mask & 2) != 0;
#else
                    expected = false;
#endif
                }
                expected_count += expected;
                bool found = false;
                for (const auto &entry : extensions) found |= !std::strcmp(entry.extensionName, name);
                CHECK(found == expected);
                const float priority = 1.0f;
                const VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                    nullptr, 0, 0, 1, &priority};
                const VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                    nullptr, 0, 1, &queue, 0, nullptr, static_cast<uint32_t>(device_names.size()),
                    device_names.data(), nullptr};
                VkDevice device{};
                CHECK(vkCreateDevice(adapter, &info, nullptr, &device) ==
                    (expected ? VK_SUCCESS : VK_ERROR_EXTENSION_NOT_PRESENT));
                if (expected) {
                    DEVICE(vkDestroyDevice);
                    vkDestroyDevice(device, nullptr);
                }
            }
            // This fixture covers the dependencies of the entries listed above.
            // Current main may advertise other extensions for this adapter.
            CHECK(size >= expected_count);
            vkDestroyInstance(instance, nullptr);
        }
        std::puts("PASS listed device extension enumeration and enablement dependencies");
        return 0;
    }
#endif
    VkInstance instance{};
    VK_CHECK(create_instance(&instance_info, nullptr, &instance));
#ifdef OSVGPU_TEST_GDI_PRESENT
    const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
        osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#endif
    INSTANCE(vkDestroyInstance);
    INSTANCE(vkEnumeratePhysicalDevices);
    INSTANCE(vkGetPhysicalDeviceProperties);
    INSTANCE(vkGetPhysicalDeviceFormatProperties);
    INSTANCE(vkEnumerateDeviceExtensionProperties);
    INSTANCE(vkCreateWin32SurfaceKHR);
    INSTANCE(vkDestroySurfaceKHR);
    INSTANCE(vkGetPhysicalDeviceWin32PresentationSupportKHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceSupportKHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    INSTANCE(vkGetPhysicalDeviceSurfaceFormatsKHR);
    INSTANCE(vkGetPhysicalDeviceSurfacePresentModesKHR);
    INSTANCE(vkCreateDevice);
    INSTANCE(vkGetDeviceProcAddr);
    uint32_t count = 0;
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
    CHECK(count == 1);
    VkPhysicalDevice physical{};
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
#ifdef OSVGPU_TEST_GDI_PRESENT
    if (argc == 2 && !std::strcmp(argv[1], "--unsupported")) {
        unsupported_checks::check_instance(gipa, instance, vk_icdGetPhysicalDeviceProcAddr);
        unsupported_checks::check_device(gipa, instance, physical);
        vkDestroyInstance(instance, nullptr);
        return 0;
    }
#else
    if (argc == 3) {
        const auto physical_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            reinterpret_cast<void *>(GetProcAddress(loader, "vk_icdGetPhysicalDeviceProcAddr")));
        CHECK(physical_proc);
        unsupported_checks::check_instance(gipa, instance, physical_proc);
        unsupported_checks::check_device(gipa, instance, physical);
        vkDestroyInstance(instance, nullptr);
        return 0;
    }
#endif
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    std::printf("adapter=%s driver=%u\n", properties.deviceName, properties.driverVersion);
    VK_CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> device_extensions(count);
    VK_CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, device_extensions.data()));
    bool swapchain_found = false;
    for (const auto &extension : device_extensions)
        if (!std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
            swapchain_found = true;
    CHECK(swapchain_found);

    const auto application_module = GetModuleHandleW(nullptr);
    WNDCLASSW window_class{};
    window_class.hInstance = application_module;
#ifdef OSVGPU_TEST_GDI_PRESENT
    window_class.style = CS_OWNDC;
#endif
    window_class.lpfnWndProc = present_window_proc;
    window_class.lpszClassName = L"OSVGPUF03Client";
    CHECK(RegisterClassW(&window_class));
#ifndef OSVGPU_TEST_GDI_PRESENT
    CHECK(SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED));
#endif
    DWORD style = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
#ifndef OSVGPU_TEST_GDI_PRESENT
    style |= WS_EX_LAYERED;
#endif
    const HWND window = CreateWindowExW(style,
        window_class.lpszClassName, L"F03 Vulkan presentation", WS_POPUP | WS_VISIBLE,
        32, 32, width, height, nullptr, nullptr, application_module, nullptr);
    CHECK(window);
#if defined(OSVGPU_TEST_GDI_PRESENT) && defined(OSVGPU_INTERNAL_VULKAN_GDI_PRESENT)
    check_output_waits();
    check_layered_generations(window);
#endif
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    CHECK(GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor));
    const auto &work_area = monitor.rcWork;
    const int x = work_area.left + (work_area.right - work_area.left - static_cast<LONG>(width)) / 2;
    const int y = work_area.top + (work_area.bottom - work_area.top - static_cast<LONG>(height)) / 2;
    CHECK(SetWindowPos(window, HWND_TOPMOST, x, y, width, height, SWP_SHOWWINDOW));
    SetForegroundWindow(window);
#ifdef OSVGPU_TEST_GDI_PRESENT
    CHECK(RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE));
#else
    {
        const HDC desktop = GetDC(nullptr);
        present_capture initial(desktop);
        CHECK(initial.bits && initial.previous && initial.previous != HGDI_ERROR);
        const uint32_t pixel = 0xff253b53;
        auto *pixels = static_cast<uint32_t *>(initial.bits);
        for (unsigned i = 0; i < width * height; ++i) pixels[i] = pixel;
        SIZE size{width, height};
        POINT zero{};
        CHECK(UpdateLayeredWindow(window, nullptr, nullptr, &size, initial.dc, &zero,
            0, nullptr, ULW_OPAQUE));
        CHECK(GdiFlush());
        ReleaseDC(nullptr, desktop);
    }
#endif
    POINT origin{};
    bool owned = false;
    for (unsigned trial = 0; trial < 60 && !owned; ++trial) {
        service_window(10);
        origin = {};
        owned = owns_client_area(window, origin);
    }
    capture_probe(window, "desktop-before-render");
    CHECK(owned);
    CHECK(!GetUpdateRect(window, nullptr, FALSE));
#ifdef OSVGPU_TEST_GDI_PRESENT
    const auto seed_dc = GetDC(window);
    present_capture seed(seed_dc);
    const bool seeded = seed.copy_from(seed_dc, 0, 0, SRCCOPY) &&
        seed.matches([](int, int) { return seed_color; });
    ReleaseDC(window, seed_dc);
#else
    const auto seed_dc = GetDC(nullptr);
    present_capture seed(seed_dc);
    bool seeded = false;
    for (unsigned attempt = 0; !seeded && attempt < 80; ++attempt) {
        service_window(10);
        seeded = seed.copy_from(seed_dc, origin.x, origin.y, SRCCOPY | CAPTUREBLT) &&
            seed.matches([](int, int) { return seed_color; });
    }
    ReleaseDC(nullptr, seed_dc);
#endif
    std::printf("seed pixel control match=%d\n", seeded);
    CHECK(seeded);
    seed_client = false;
    VkWin32SurfaceCreateInfoKHR surface_info{};
    surface_info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    surface_info.hinstance = application_module;
    surface_info.hwnd = window;
#ifdef OSVGPU_TEST_GDI_PRESENT
    const auto initial_properties = client_property_count(window);
#endif
    VkSurfaceKHR surface{};
    VK_CHECK(vkCreateWin32SurfaceKHR(instance, &surface_info, nullptr, &surface));
    CHECK(surface && vkGetPhysicalDeviceWin32PresentationSupportKHR(physical, 0));
#ifdef OSVGPU_TEST_GDI_PRESENT
    CHECK(client_property_count(window) == initial_properties + 1);
#endif
    VkBool32 supported{};
    VK_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(physical, 0, surface, &supported));
    CHECK(supported == VK_TRUE);
    VkSurfaceCapabilitiesKHR caps{};
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    CHECK(caps.currentExtent.width == width && caps.currentExtent.height == height);
    CHECK(caps.minImageExtent.width == width && caps.minImageExtent.height == height &&
        caps.maxImageExtent.width == width && caps.maxImageExtent.height == height);
    CHECK(caps.minImageCount == 2 && caps.maxImageCount == 8);
    CHECK(caps.currentTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR &&
        caps.supportedTransforms == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR &&
        caps.supportedCompositeAlpha == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
    CHECK(caps.maxImageArrayLayers == 1 && caps.supportedUsageFlags == (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT));
    VkSurfaceFormatKHR format{};
    count = 1;
    VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, &format));
    CHECK(count == 1 && format.format == VK_FORMAT_B8G8R8A8_UNORM &&
        format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
    VkFormatProperties format_properties{};
    vkGetPhysicalDeviceFormatProperties(physical, format.format, &format_properties);
    CHECK(format_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkPresentModeKHR mode{};
    count = 1;
    VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &count, &mode));
    CHECK(count == 1 && mode == VK_PRESENT_MODE_FIFO_KHR);

    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        nullptr, 0, 0, 1, &priority};
    const char *swapchain_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    const VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        nullptr, 0, 1, &queue_info, 0, nullptr, 1, &swapchain_extension, nullptr};
    VkDevice device{};
    VK_CHECK(vkCreateDevice(physical, &device_info, nullptr, &device));
    DEVICE(vkDestroyDevice);
    DEVICE(vkGetDeviceQueue);
    DEVICE(vkCreateSwapchainKHR);
    DEVICE(vkDestroySwapchainKHR);
    DEVICE(vkGetSwapchainImagesKHR);
    DEVICE(vkAcquireNextImageKHR);
    DEVICE(vkQueuePresentKHR);
    DEVICE(vkQueueSubmit);
    DEVICE(vkQueueWaitIdle);
    DEVICE(vkCreateSemaphore);
    DEVICE(vkDestroySemaphore);
    DEVICE(vkCreateFence);
    DEVICE(vkGetFenceStatus);
    DEVICE(vkWaitForFences);
    DEVICE(vkResetFences);
    DEVICE(vkDestroyFence);
    DEVICE(vkCreateRenderPass);
    DEVICE(vkDestroyRenderPass);
    DEVICE(vkCreateFramebuffer);
    DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateImageView);
    DEVICE(vkDestroyImageView);
    DEVICE(vkCreateCommandPool);
    DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkDestroyCommandPool);
    DEVICE(vkBeginCommandBuffer);
    DEVICE(vkEndCommandBuffer);
    DEVICE(vkCmdBeginRenderPass);
    DEVICE(vkCmdClearAttachments);
    DEVICE(vkCmdEndRenderPass);
#ifdef OSVGPU_TEST_GDI_PRESENT
    DEVICE(vkCmdPipelineBarrier);
#endif

    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);
    CHECK(queue);
    VkSwapchainCreateInfoKHR swapchain_info{};
    swapchain_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    swapchain_info.surface = surface;
    swapchain_info.minImageCount = caps.minImageCount;
    swapchain_info.imageFormat = format.format;
    swapchain_info.imageColorSpace = format.colorSpace;
    swapchain_info.imageExtent = caps.currentExtent;
    swapchain_info.imageArrayLayers = 1;
    swapchain_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    swapchain_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    swapchain_info.preTransform = caps.currentTransform;
    swapchain_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    swapchain_info.presentMode = mode;
#ifdef OSVGPU_TEST_GDI_PRESENT
    // These malformed calls are separate from the positive Vulkan sequence.
    const auto reject = [&](auto change) {
        reject_swapchain(vkCreateSwapchainKHR, device, swapchain_info, change);
    };
    reject([](auto &i) { i.flags = VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR; });
    reject([](auto &i) { i.imageFormat = VK_FORMAT_R8G8B8A8_UNORM; });
    reject([](auto &i) { i.imageColorSpace = VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT; });
    reject([](auto &i) { ++i.imageArrayLayers; });
    reject([](auto &i) { i.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT; });
    reject([](auto &i) { i.imageSharingMode = VK_SHARING_MODE_CONCURRENT; });
    reject([](auto &i) { i.preTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR; });
    reject([](auto &i) { i.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; });
    reject([](auto &i) { i.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR; });
    reject([](auto &i) { ++i.imageExtent.width; });
    reject([](auto &i) { ++i.imageExtent.height; });
    reject([&](auto &i) { i.minImageCount = caps.minImageCount - 1; });
    reject([&](auto &i) { i.minImageCount = caps.maxImageCount + 1; });
    for (uint32_t n = caps.minImageCount; n <= caps.maxImageCount; ++n) {
        VkSwapchainKHR control{};
        auto info = swapchain_info;
        info.minImageCount = n;
        info.clipped = n % 2 ? VK_TRUE : VK_FALSE;
        // These two fields are ignored with exclusive sharing.
        const uint32_t ignored[] = {91, 92};
        info.queueFamilyIndexCount = 2;
        info.pQueueFamilyIndices = ignored;
        VK_CHECK(vkCreateSwapchainKHR(device, &info, nullptr, &control));
        uint32_t image_count = 0;
        VK_CHECK(vkGetSwapchainImagesKHR(device, control, &image_count, nullptr));
        CHECK(image_count >= n && image_count <= caps.maxImageCount);
        vkDestroySwapchainKHR(device, control, nullptr);
    }
    std::puts("create contract: all counts; both clipped values; exclusive ignores families; malformed fields rejected");
    VkSwapchainKHR retired{};
    VK_CHECK(vkCreateSwapchainKHR(device, &swapchain_info, nullptr, &retired));
    auto fail_info = swapchain_info;
    fail_info.oldSwapchain = retired;
    const VkAllocationCallbacks fail_allocator{nullptr, reject_allocation, reject_reallocation,
        ignore_free, nullptr, nullptr};
    VkSwapchainKHR failed{};
    CHECK(vkCreateSwapchainKHR(device, &fail_info, &fail_allocator, &failed) == VK_ERROR_OUT_OF_HOST_MEMORY);
    // With the failed replacement having retired the only old chain, the HWND
    // is available for a fresh swapchain without an oldSwapchain argument.
    VkSwapchainKHR fresh{};
    VK_CHECK(vkCreateSwapchainKHR(device, &swapchain_info, nullptr, &fresh));
    vkDestroySwapchainKHR(device, fresh, nullptr);
    vkDestroySwapchainKHR(device, retired, nullptr);
    std::puts("failed replacement retires the old HWND reservation");
#endif
    VkSwapchainKHR swapchain{};
    VK_CHECK(vkCreateSwapchainKHR(device, &swapchain_info, nullptr, &swapchain));
    VK_CHECK(vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr));
    CHECK(count >= caps.minImageCount && count >= 2);
    uint32_t short_count = 1;
    VkImage first{};
    CHECK(vkGetSwapchainImagesKHR(device, swapchain, &short_count, &first) == VK_INCOMPLETE &&
        short_count == 1 && first);
    std::vector<VkImage> images(count);
    VK_CHECK(vkGetSwapchainImagesKHR(device, swapchain, &count, images.data()));
    CHECK(images[0] == first && images[0] != images[1] && images[1]);
#ifdef OSVGPU_TEST_GDI_PRESENT
    // Robustness against deliberately invalid destruction, outside the
    // positive sequence. The ownership guard preserves the WDDM allocation.
    DEVICE(vkDestroyImage);
    const auto live_before = osvgpu_fake_kmt::live_allocations;
    vkDestroyImage(device, images[0], nullptr);
    CHECK(osvgpu_fake_kmt::live_allocations == live_before);
#endif

    const VkAttachmentDescription attachment{0, format.format, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    const VkAttachmentReference color_attachment{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_attachment;
    const VkRenderPassCreateInfo render_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        nullptr, 0, 1, &attachment, 1, &subpass, 0, nullptr};
    VkRenderPass pass{};
    VK_CHECK(vkCreateRenderPass(device, &render_info, nullptr, &pass));
    const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
    VkCommandPool pool{};
    VK_CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &pool));
    const VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer command{};
    VK_CHECK(vkAllocateCommandBuffers(device, &command_info, &command));
    const VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, nullptr, 0};
    VkSemaphore acquired{}, rendered[3]{};
    VK_CHECK(vkCreateSemaphore(device, &semaphore_info, nullptr, &acquired));
    for (auto &semaphore : rendered)
        VK_CHECK(vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore));
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence{}, submission_fence{};
    VK_CHECK(vkCreateFence(device, &fence_info, nullptr, &fence));
    VK_CHECK(vkCreateFence(device, &fence_info, nullptr, &submission_fence));

#ifdef OSVGPU_TEST_GDI_PRESENT
    const HWND lost_window = CreateWindowExW(0, window_class.lpszClassName, L"F03 lost surface",
        WS_POPUP, 0, 0, width, height, nullptr, nullptr, application_module, nullptr);
    CHECK(lost_window);
    auto lost_surface_info = surface_info;
    lost_surface_info.hwnd = lost_window;
    VkSurfaceKHR lost_surface{};
    VK_CHECK(vkCreateWin32SurfaceKHR(instance, &lost_surface_info, nullptr, &lost_surface));
    // On this new HWND the surface identity is its only property at this point.
    ATOM lost_identity = 0;
    EnumPropsExW(lost_window, [](HWND, LPWSTR key, HANDLE, ULONG_PTR out) -> int {
        const ATOM atom = IS_INTRESOURCE(key) ?
            static_cast<ATOM>(reinterpret_cast<ULONG_PTR>(key)) : GlobalFindAtomW(key);
        *reinterpret_cast<ATOM *>(out) = atom;
        return 1;
    }, reinterpret_cast<ULONG_PTR>(&lost_identity));
    CHECK(lost_identity);
    auto lost_create_info = swapchain_info;
    lost_create_info.surface = lost_surface;
    VkSwapchainKHR lost_swapchain{};
    VK_CHECK(vkCreateSwapchainKHR(device, &lost_create_info, nullptr, &lost_swapchain));
    uint32_t lost_count = 2;
    VkImage lost_images[2]{};
    VK_CHECK(vkGetSwapchainImagesKHR(device, lost_swapchain, &lost_count, lost_images));
    uint32_t lost_index{};
    VK_CHECK(vkAcquireNextImageKHR(device, lost_swapchain, 0, nullptr, fence, &lost_index));
    VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
    VK_CHECK(vkResetFences(device, 1, &fence));
#endif
    VkImageView surviving_view{};
    VkSurfaceKHR alias_surface{};
    VkSwapchainKHR active_after_retirement{};
    VK_CHECK(vkCreateWin32SurfaceKHR(instance, &surface_info, nullptr, &alias_surface));
    LARGE_INTEGER clock_frequency{}, completed[3]{};
    CHECK(QueryPerformanceFrequency(&clock_frequency));
    for (unsigned frame = 0; frame < 3; ++frame) {
        uint32_t index = UINT32_MAX;
        CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
        VK_CHECK(vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, fence, &index));
        CHECK(index < count);
#ifdef OSVGPU_TEST_GDI_PRESENT
        const VkPresentInfoKHR state_control{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr,
            0, nullptr, 1, &swapchain, &index, nullptr};
        if (!frame) CHECK(vkQueuePresentKHR(queue, &state_control) == VK_ERROR_UNKNOWN);
#endif
        VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));

        const VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr,
            0, images[index], VK_IMAGE_VIEW_TYPE_2D, format.format, {},
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkImageView view{};
        VK_CHECK(vkCreateImageView(device, &view_info, nullptr, &view));
        const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            nullptr, 0, pass, 1, &view, width, height, 1};
        VkFramebuffer framebuffer{};
        VK_CHECK(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer));
        const VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        VK_CHECK(vkBeginCommandBuffer(command, &begin_info));
        VkClearValue clear{};
        clear.color.float32[frame % 2 ? 1 : 0] = 1.0f;
        clear.color.float32[3] = 1.0f;
        const VkRenderPassBeginInfo begin_pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            nullptr, pass, framebuffer, {{0, 0}, {width, height}}, 1, &clear};
        vkCmdBeginRenderPass(command, &begin_pass, VK_SUBPASS_CONTENTS_INLINE);
        VkClearAttachment inset{};
        inset.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        inset.clearValue.color.float32[2] = inset.clearValue.color.float32[3] = 1.0f;
        const VkClearRect rect{{{4, 3}, {9, 7}}, 0, 1};
        vkCmdClearAttachments(command, 1, &inset, 1, &rect);
        vkCmdEndRenderPass(command);
#ifdef OSVGPU_TEST_GDI_PRESENT
        if (frame == 1) {
            const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
                0, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, lost_images[lost_index],
                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
            osvgpu_fake_kmt::revoke_window = lost_window;
            osvgpu_fake_kmt::revoke_identity = lost_identity;
        }
#endif
        VK_CHECK(vkEndCommandBuffer(command));
        const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &acquired, &wait_stage,
            1, &command, 1, &rendered[frame]};
        VkResult result = VK_NOT_READY;
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &rendered[frame],
            1, &swapchain, &index, &result};
#ifdef OSVGPU_TEST_GDI_PRESENT
        const VkSwapchainKHR mixed_chains[]{lost_swapchain, swapchain};
        const uint32_t mixed_indices[]{lost_index, index};
        VkResult mixed_results[]{VK_NOT_READY, VK_NOT_READY};
        if (frame == 1) {
            present.swapchainCount = 2;
            present.pSwapchains = mixed_chains;
            present.pImageIndices = mixed_indices;
            present.pResults = mixed_results;
        }
#endif
        if (frame == 2) {
            auto next = swapchain_info;
            next.surface = alias_surface;
            next.oldSwapchain = swapchain;
            next.clipped = VK_TRUE;
            VK_CHECK(vkCreateSwapchainKHR(device, &next, nullptr, &active_after_retirement));
            CHECK(active_after_retirement && active_after_retirement != swapchain);
        }
        service_window(0);
        CHECK(!GetUpdateRect(window, nullptr, FALSE));
        POINT frame_origin{};
        CHECK(owns_client_area(window, frame_origin));
        frame_work work{vkQueueSubmit, vkQueuePresentKHR, queue, &submit, &present, submission_fence};
#ifdef OSVGPU_TEST_GDI_PRESENT
        work.cycle_control = frame == 0;
#endif
        const HANDLE thread = CreateThread(nullptr, 0, submit_and_present, &work, 0, nullptr);
        CHECK(thread);
        const auto started = GetTickCount64();
        while (WaitForSingleObject(thread, 0) == WAIT_TIMEOUT) {
            CHECK(GetTickCount64() - started < 10000);
            service_window(10);
        }
        CHECK(WaitForSingleObject(thread, 0) == WAIT_OBJECT_0);
        CloseHandle(thread);
        VK_CHECK(work.submitted);
#ifdef OSVGPU_TEST_GDI_PRESENT
        if (!frame) CHECK(work.cycle_result == VK_ERROR_UNKNOWN);
#endif
#ifdef OSVGPU_TEST_GDI_PRESENT
        if (frame == 1) {
            CHECK(work.presented == VK_ERROR_SURFACE_LOST_KHR);
            CHECK(mixed_results[0] == VK_ERROR_SURFACE_LOST_KHR && mixed_results[1] == VK_SUCCESS);
            CHECK(osvgpu_fake_kmt::identity_revoked && IsWindow(lost_window));
            CHECK(DestroyWindow(lost_window));
            VkBool32 lost_support{};
            CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(physical, 0, lost_surface, &lost_support) ==
                VK_ERROR_SURFACE_LOST_KHR);
            vkDestroySwapchainKHR(device, lost_swapchain, nullptr);
            vkDestroySurfaceKHR(instance, lost_surface, nullptr);
            std::puts("mixed pResults: old HWND generation lost during readback, live HWND presents");
        } else
#endif
        {
            VK_CHECK(work.presented);
            CHECK(result == VK_SUCCESS);
        }
#ifdef OSVGPU_TEST_GDI_PRESENT
        CHECK(vkQueuePresentKHR(queue, &state_control) == VK_ERROR_UNKNOWN);
#endif
        completed[frame] = work.present_end;
        std::printf("present-api frame=%u entry=%lld return=%lld frequency=%lld\n",
            frame, work.present_start.QuadPart, work.present_end.QuadPart, clock_frequency.QuadPart);
        const auto expected = [&](int x, int y) {
            if (x >= 4 && x < 13 && y >= 3 && y < 10) return RGB(0, 0, 255);
            return frame % 2 ? RGB(0, 255, 0) : RGB(255, 0, 0);
        };
        bool matched = false;
        HDC screen_dc = GetDC(nullptr);
        CHECK(screen_dc);
        present_capture client(screen_dc), screen(screen_dc);
        for (unsigned attempt = 0; !matched && attempt < 60; ++attempt) {
            service_window(attempt ? 10 : 0);
            POINT position{};
            if (!owns_client_area(window, position)) continue;
            const HDC window_dc = GetDC(window);
            const bool client_ok = client.copy_from(window_dc, 0, 0, SRCCOPY);
            if (window_dc) ReleaseDC(window, window_dc);
            const bool window_match = client_ok && client.matches(expected);
            const bool screen_match = screen.copy_from(screen_dc, position.x, position.y, SRCCOPY | CAPTUREBLT) &&
                screen.matches(expected);
#ifdef OSVGPU_TEST_GDI_PRESENT
            matched = window_match;
#else
            matched = screen_match;
#endif
            if (matched)
                std::printf("frame=%u window_exact=%d screen_exact=%d\n", frame, window_match, screen_match);
        }
        ReleaseDC(nullptr, screen_dc);
        if (!matched) capture_probe(window, "desktop-after-present-failed");
        CHECK(matched);
        DWORD session = 0;
        CHECK(ProcessIdToSessionId(GetCurrentProcessId(), &session));
        std::printf("frame=%u image=%u exact_rgb_pixels=%u session=%lu console=%lu owned=1\n",
            frame, index, width * height, session, WTSGetActiveConsoleSessionId());
        VK_CHECK(vkWaitForFences(device, 1, &submission_fence, VK_TRUE, 5000000000ull));
        VK_CHECK(vkResetFences(device, 1, &submission_fence));
        VK_CHECK(vkResetFences(device, 1, &fence));
        vkDestroyFramebuffer(device, framebuffer, nullptr);
        if (frame == 2) surviving_view = view;
        else vkDestroyImageView(device, view, nullptr);
    }

    MONITORINFOEXW pacing_monitor{};
    pacing_monitor.cbSize = sizeof(pacing_monitor);
    DEVMODEW display_mode{};
    display_mode.dmSize = sizeof(display_mode);
    UINT refresh_hz = 60;
#ifndef OSVGPU_TEST_GDI_PRESENT
    CHECK(GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &pacing_monitor));
    CHECK(EnumDisplaySettingsW(pacing_monitor.szDevice, ENUM_CURRENT_SETTINGS, &display_mode));
    refresh_hz = display_mode.dmDisplayFrequency;
    CHECK(refresh_hz > 1);
#endif
    for (unsigned pair = 0; pair < 2; ++pair) {
        const double interval_ms = 1000.0 *
            (completed[pair + 1].QuadPart - completed[pair].QuadPart) / clock_frequency.QuadPart;
        CHECK(interval_ms + 1.0 >= 1000.0 / refresh_hz);
        std::printf("pacing pair=%u interval_ms=%.3f refresh_hz=%u\n", pair, interval_ms, refresh_hz);
    }
#ifdef OSVGPU_TEST_GDI_PRESENT
    // Invalid-use robustness control, separate from the positive retired present.
    uint32_t retired_index{};
    CHECK(vkAcquireNextImageKHR(device, swapchain, 0, nullptr, fence, &retired_index) ==
        VK_ERROR_OUT_OF_DATE_KHR);
    CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
#endif
#if defined(OSVGPU_TEST_GDI_PRESENT) && defined(OSVGPU_INTERNAL_VULKAN_GDI_PRESENT)
    {
        uint32_t n = 2, indices[2]{};
        VkImage ready_images[2]{};
        VK_CHECK(vkGetSwapchainImagesKHR(device, active_after_retirement, &n, ready_images));
        CHECK(n == 2);
        for (uint32_t &index : indices) {
            VK_CHECK(vkAcquireNextImageKHR(device, active_after_retirement, 0, nullptr, fence, &index));
            VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
            VK_CHECK(vkResetFences(device, 1, &fence));
        }
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        VK_CHECK(vkBeginCommandBuffer(command, &begin));
        VkImageMemoryBarrier barriers[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            barriers[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
                0, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, ready_images[indices[i]],
                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        }
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
        VK_CHECK(vkEndCommandBuffer(command));
        const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr,
            1, &command, 0, nullptr};
        VK_CHECK(vkQueueSubmit(queue, 1, &submit, submission_fence));
        VK_CHECK(vkWaitForFences(device, 1, &submission_fence, VK_TRUE, 5000000000ull));
        refresh_pulses = CreateSemaphoreW(nullptr, 2, 2, nullptr);
        CHECK(refresh_pulses);
        SetEnvironmentVariableW(L"OSVGPU_F03_PULSE_FIXTURE", L"1");
        SetEnvironmentVariableW(L"OSVGPU_VULKAN_PRESENT_TRACE", nullptr);
        for (const uint32_t &index : indices) {
            const VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr,
                0, nullptr, 1, &active_after_retirement, &index, nullptr};
            VK_CHECK(vkQueuePresentKHR(queue, &present));
        }
        CHECK(published_count == 2 && published_sequence[0] == 1 && published_sequence[1] == 2);
        CHECK(WaitForSingleObject(refresh_pulses, 0) == WAIT_TIMEOUT);
        CloseHandle(refresh_pulses);
        refresh_pulses = nullptr;
        SetEnvironmentVariableW(L"OSVGPU_F03_PULSE_FIXTURE", nullptr);
        std::puts("PASS back-to-back queued images consume distinct refresh pulses");
    }
#endif
    std::puts("retired swapchain: acquired image presented");
    capture_probe(window, "desktop-after-sequence");
    VK_CHECK(vkQueueWaitIdle(queue));
    CHECK(SetWindowPos(window, nullptr, 0, 0, width + 2, height + 3, SWP_NOMOVE | SWP_NOZORDER));
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    CHECK(caps.currentExtent.width == width + 2 && caps.currentExtent.height == height + 3);
    uint32_t resized_image{};
    CHECK(vkAcquireNextImageKHR(device, active_after_retirement, 0, nullptr, fence, &resized_image) == VK_ERROR_OUT_OF_DATE_KHR);
    CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
    ShowWindow(window, SW_MINIMIZE);
    uint32_t minimized_image = UINT32_MAX;
    CHECK(vkAcquireNextImageKHR(device, active_after_retirement, 0, nullptr, fence, &minimized_image) == VK_ERROR_OUT_OF_DATE_KHR);
    CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
    std::puts("resize=OUT_OF_DATE minimized=OUT_OF_DATE");

    ShowWindow(window, SW_RESTORE);
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    CHECK(caps.currentExtent.width == width + 2 && caps.currentExtent.height == height + 3);
    VkSurfaceKHR replacement_surface{};
    VK_CHECK(vkCreateWin32SurfaceKHR(instance, &surface_info, nullptr, &replacement_surface));
    swapchain_info.surface = replacement_surface;
    swapchain_info.imageExtent = caps.currentExtent;
    swapchain_info.oldSwapchain = active_after_retirement;
    swapchain_info.clipped = VK_TRUE;
    VkSwapchainKHR replacement{};
    VK_CHECK(vkCreateSwapchainKHR(device, &swapchain_info, nullptr, &replacement));
    CHECK(replacement && replacement != swapchain);
    vkDestroySwapchainKHR(device, active_after_retirement, nullptr);
    vkDestroySwapchainKHR(device, swapchain, nullptr);
    vkDestroyImageView(device, surviving_view, nullptr);
    VK_CHECK(vkGetSwapchainImagesKHR(device, replacement, &count, nullptr));
    std::vector<bool> held(count, false);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t index = UINT32_MAX;
        VK_CHECK(vkAcquireNextImageKHR(device, replacement, 0, nullptr, fence, &index));
        CHECK(index < count && !held[index]);
        held[index] = true;
        VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
        VK_CHECK(vkResetFences(device, 1, &fence));
    }
    uint32_t unavailable = UINT32_MAX;
    CHECK(vkAcquireNextImageKHR(device, replacement, 0, nullptr, fence, &unavailable) == VK_NOT_READY);
    CHECK(vkAcquireNextImageKHR(device, replacement, 1000000, nullptr, fence, &unavailable) == VK_TIMEOUT);
    CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
    std::puts("replacement=distinct exhausted=NOT_READY,TIMEOUT");

    vkDestroyFence(device, submission_fence, nullptr);
    vkDestroyFence(device, fence, nullptr);
    for (auto semaphore : rendered)
        vkDestroySemaphore(device, semaphore, nullptr);
    vkDestroySemaphore(device, acquired, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    vkDestroySwapchainKHR(device, replacement, nullptr);
#ifdef OSVGPU_TEST_GDI_PRESENT
    CHECK(osvgpu_fake_kmt::clears == 6 && osvgpu_fake_kmt::readbacks == 6);
    CHECK(osvgpu_fake_kmt::live_allocations == 0);
    CHECK(client_property_count(window) == initial_properties + 3);
    std::puts("destroy swapchain: zero allocations and window reservation released");
#endif
    vkDestroyDevice(device, nullptr);
    vkDestroySurfaceKHR(instance, replacement_surface, nullptr);
    vkDestroySurfaceKHR(instance, alias_surface, nullptr);
    vkDestroySurfaceKHR(instance, surface, nullptr);
#ifdef OSVGPU_TEST_GDI_PRESENT
    CHECK(client_property_count(window) == initial_properties);
    std::puts("destroy surface: window property released");
#endif
#ifdef OSVGPU_TEST_GDI_PRESENT
    POINT covered_position{};
    CHECK(ClientToScreen(window, &covered_position));
    const HWND cover = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        window_class.lpszClassName, L"F03 occlusion control", WS_POPUP | WS_VISIBLE,
        covered_position.x, covered_position.y, width, height, nullptr, nullptr, application_module, nullptr);
    CHECK(cover);
    CHECK(SetWindowPos(cover, HWND_TOPMOST, covered_position.x, covered_position.y, width, height, SWP_SHOWWINDOW));
    service_window(10);
    CHECK(WindowFromPoint(covered_position) == cover);
    CHECK(!owns_client_area(window, covered_position));
    CHECK(DestroyWindow(cover));
    std::puts("occlusion control: covered client rejected");
#endif
    CHECK(DestroyWindow(window));
    CHECK(UnregisterClassW(window_class.lpszClassName, application_module));
    vkDestroyInstance(instance, nullptr);
    std::puts("PASS Vulkan GDI presentation");
}
