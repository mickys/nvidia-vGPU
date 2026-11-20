#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static const DWORD settle_ms = 400;
static const RECT patch = {60, 35, 140, 95};
static const POINT sample = {100, 70};
static const POINT guard = {30, 25};
static const COLORREF background = RGB(29, 47, 83);
static const COLORREF colors[] = {
    RGB(203, 41, 67), RGB(37, 191, 73), RGB(53, 89, 211), RGB(203, 41, 67)
};
static COLORREF paint_color;
static unsigned requested, completed;
static ULONGLONG probe_start;

__attribute__((format(printf, 1, 2)))
static void log_line(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    fflush(stdout);
}

static ULONGLONG call_begin(const char *context, const char *api)
{
    log_line("frame=%u elapsed_ms=%llu context=%s api=%s phase=begin\n",
             requested, GetTickCount64() - probe_start, context, api);
    return GetTickCount64();
}

static void call_end(const char *context, const char *api, ULONGLONG start)
{
    ULONGLONG end = GetTickCount64();
    log_line("frame=%u elapsed_ms=%llu context=%s api=%s phase=end duration_ms=%llu\n",
             requested, end - probe_start, context, api, end - start);
}

/* MinGW GCC expression preserves conditional evaluation at each call site.
 * Keep the timestamp local so synchronous window callbacks can nest markers. */
#define TRACE(context, api, ...) __extension__ ({ \
    ULONGLONG call_start = call_begin(context, #api); \
    __typeof__(api(__VA_ARGS__)) call_result = api(__VA_ARGS__); \
    call_end(context, #api, call_start); \
    call_result; \
})

static unsigned long argb(COLORREF pixel)
{
    return 0xff000000UL | ((unsigned long)GetRValue(pixel) << 16) |
           ((unsigned long)GetGValue(pixel) << 8) | GetBValue(pixel);
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_PAINT) {
        PAINTSTRUCT paint = {0};
        HDC dc = TRACE("wm_paint", BeginPaint, window, &paint);
        BOOL filled = FALSE;
        if (dc) {
            HBRUSH brush = (HBRUSH)TRACE("wm_paint", GetStockObject, DC_BRUSH);
            filled = TRACE("paint_background", SetDCBrushColor, dc, background) != CLR_INVALID &&
                TRACE("paint_background", FillRect, dc, &paint.rcPaint, brush) &&
                TRACE("paint_patch", SetDCBrushColor, dc, paint_color) != CLR_INVALID &&
                TRACE("paint_patch", FillRect, dc, &patch, brush);
        }
        BOOL ended = TRACE("wm_paint", EndPaint, window, &paint);
        if (filled && ended && dc && TRACE("wm_paint", GdiFlush) &&
            TRACE("paint_patch", PtInRect, &paint.rcPaint, sample) &&
            TRACE("paint_guard", PtInRect, &paint.rcPaint, guard))
            completed = requested;
        return 0;
    }
    return TRACE("window_proc", DefWindowProcW, window, message, wp, lp);
}

struct display_selection {
    const wchar_t *name;
    MONITORINFOEXW info;
    HMONITOR monitor;
};

static BOOL CALLBACK select_display(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM data)
{
    struct display_selection *selection = (struct display_selection *)data;
    MONITORINFOEXW info = {.cbSize = sizeof(info)};
    (void)dc;
    (void)rect;
    if (TRACE("setup", GetMonitorInfoW, monitor, (MONITORINFO *)&info) &&
        (selection->name ? !_wcsicmp(info.szDevice, selection->name) :
         (info.dwFlags & MONITORINFOF_PRIMARY) != 0)) {
        selection->info = info;
        selection->monitor = monitor;
    }
    return TRUE;
}

static void stage(ULONGLONG start, const char *name)
{
    log_line("frame=%u elapsed_ms=%llu stage=%s\n", requested,
             GetTickCount64() - start, name);
}

static BOOL settle_desktop(ULONGLONG start, DWORD budget)
{
    ULONGLONG until = GetTickCount64() - start + settle_ms;
    if (until > budget)
        until = budget;

    for (;;) {
        ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= until)
            return elapsed < budget;
        DWORD wait = TRACE("desktop_settle", MsgWaitForMultipleObjectsEx, 0, NULL,
                           (DWORD)(until - elapsed), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (wait == WAIT_FAILED)
            return FALSE;

        MSG message;
        while (TRACE("desktop_settle", PeekMessageW, &message, NULL, 0, 0, PM_REMOVE)) {
            TRACE("desktop_settle", DispatchMessageW, &message);
            if (GetTickCount64() - start >= until)
                break;
        }
    }
}

static int observe(HWND window, HMONITOR monitor, DWORD budget, ULONGLONG start,
                   HANDLE results)
{
    BOOL all_match = TRUE;
    for (unsigned i = 0; i < ARRAYSIZE(colors); ++i) {
        MSG message;
        if (GetTickCount64() - start >= budget)
            return 2;
        while (TRACE("pre_paint", PeekMessageW, &message, window, 0, 0, PM_REMOVE)) {
            TRACE("pre_paint", DispatchMessageW, &message);
            if (GetTickCount64() - start >= budget)
                return 2;
        }

        requested = i + 1;
        paint_color = colors[i];
        stage(start, "paint");
        if (!TRACE("paint", InvalidateRect, window, NULL, FALSE) ||
            !TRACE("paint", UpdateWindow, window) || completed != requested || TRACE("paint", GetUpdateRect, window, NULL, FALSE)) {
            log_line("paint_incomplete requested=%u completed=%u\n", requested, completed);
            return 1;
        }
        stage(start, "paint_complete");

        POINT screen = sample, screen_guard = guard;
        if (!TRACE("patch_coordinates", ClientToScreen, window, &screen) ||
            !TRACE("guard_coordinates", ClientToScreen, window, &screen_guard))
            return 1;
        POINT roundtrip = screen;
        if (!TRACE("patch_coordinates", ScreenToClient, window, &roundtrip) ||
            roundtrip.x != sample.x || roundtrip.y != sample.y)
            return 1;

        if (GetTickCount64() - start >= budget)
            return 2;
        stage(start, "client_read");
        HDC dc = TRACE("client_read", GetDC, window);
        COLORREF client = dc ? TRACE("client_patch", GetPixel, dc, sample.x, sample.y) : CLR_INVALID;
        COLORREF client_guard = dc ?
            TRACE("client_guard", GetPixel, dc, guard.x, guard.y) : CLR_INVALID;
        if (dc)
            TRACE("client_read", ReleaseDC, window, dc);
        char record[640];
        int client_length = snprintf(record, sizeof(record),
                                     "frame=%u client_colorref=%08lX client_guard=%08lX\n",
                                     requested, (unsigned long)client, (unsigned long)client_guard);
        if (client_length < 0 || (size_t)client_length >= sizeof(record))
            return 1;
        log_line("%s", record);

        stage(start, "desktop_settle");
        if (!settle_desktop(start, budget))
            return GetTickCount64() - start >= budget ? 2 : 1;

        stage(start, "desktop_read");
        HWND hit = TRACE("desktop_patch", WindowFromPoint, screen);
        DWORD pid = 0;
        TRACE("desktop_patch", GetWindowThreadProcessId, hit, &pid);
        BOOL owned = hit == window && pid == TRACE("desktop_patch", GetCurrentProcessId) &&
            TRACE("desktop_guard", WindowFromPoint, screen_guard) == window &&
            TRACE("desktop_patch", MonitorFromPoint, screen, MONITOR_DEFAULTTONULL) == monitor &&
            TRACE("desktop_guard", MonitorFromPoint, screen_guard, MONITOR_DEFAULTTONULL) == monitor;
        dc = TRACE("desktop_read", GetDC, NULL);
        COLORREF desktop = dc ? TRACE("desktop_patch", GetPixel, dc, screen.x, screen.y) : CLR_INVALID;
        COLORREF desktop_guard = dc ?
            TRACE("desktop_guard", GetPixel, dc, screen_guard.x, screen_guard.y) : CLR_INVALID;
        if (dc)
            TRACE("desktop_read", ReleaseDC, NULL, dc);
        BOOL match = owned && client == paint_color && client_guard == background &&
            desktop == paint_color && desktop_guard == background;
        DWORD observer_pid = TRACE("desktop_summary", GetCurrentProcessId);
        char *summary = record + client_length;
        size_t summary_size = sizeof(record) - (size_t)client_length;
        int summary_length = snprintf(summary, summary_size,
                 "frame=%u client_xy=%ld,%ld screen_xy=%ld,%ld guard_xy=%ld,%ld"
                 " hwnd=%p hit=%p pid=%lu observer_pid=%lu owned=%d"
                 " expected_argb=%08lX desktop_colorref=%08lX"
                 " desktop_argb=%08lX desktop_guard=%08lX"
                 " expected_guard=%08lX match=%d\n",
                 requested, sample.x, sample.y, screen.x, screen.y, screen_guard.x,
                 screen_guard.y, (void *)window, (void *)hit, (unsigned long)pid,
                 (unsigned long)observer_pid, owned, argb(paint_color),
                 (unsigned long)desktop,
                 desktop == CLR_INVALID ? (unsigned long)CLR_INVALID : argb(desktop),
                 (unsigned long)desktop_guard,
                 (unsigned long)background, match);
        if (summary_length < 0 || (size_t)summary_length >= summary_size)
            return 1;
        if (results != INVALID_HANDLE_VALUE) {
            DWORD length = (DWORD)(client_length + summary_length);
            DWORD written;
            /* Keep stdout out of the result write and flush sequence. */
            if (!WriteFile(results, record, length, &written, NULL) ||
                written != length || !FlushFileBuffers(results)) {
                fputs("result_file_write_failed\n", stderr);
                return GetTickCount64() - start >= budget ? 2 : 1;
            }
        }
        log_line("%s", summary);
        if (GetTickCount64() - start >= budget)
            return 2;
        all_match = all_match && match;
    }
    return all_match ? 0 : 1;
}

int wmain(int argc, wchar_t **argv)
{
    DWORD budget = 5000;
    ULONGLONG start = probe_start = GetTickCount64();
    if (argc > 4)
        return 3;
    if (argc >= 3) {
        wchar_t *end;
        unsigned long value = wcstoul(argv[2], &end, 10);
        if (argv[2][0] < L'0' || argv[2][0] > L'9' || *end || value < 1 || value > 60000)
            return 3;
        budget = value;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    stage(start, "setup");
    if (!TRACE("setup", SetProcessDPIAware) && !TRACE("setup", IsProcessDPIAware))
        return 3;
    struct display_selection selection = {.name = argc > 1 ? argv[1] : NULL};
    if (!TRACE("setup", EnumDisplayMonitors, NULL, NULL, select_display, (LPARAM)&selection) ||
        !selection.monitor) {
        log_line("display_unavailable\n");
        return 3;
    }
    RECT bounds = selection.info.rcMonitor;
    log_line("display=%ls bounds=%ld,%ld,%ld,%ld budget_ms=%lu\n", selection.info.szDevice,
             bounds.left, bounds.top, bounds.right, bounds.bottom, (unsigned long)budget);

    HINSTANCE instance = TRACE("setup", GetModuleHandleW, NULL);
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .hInstance = instance,
                     .lpszClassName = L"OSVGPUDesktopPaint"};
    if (bounds.right - bounds.left < 340 || bounds.bottom - bounds.top < 240 ||
        !TRACE("setup", RegisterClassW, &cls))
        return 3;
    HWND window = TRACE("setup", CreateWindowExW, WS_EX_TOPMOST, cls.lpszClassName,
                        L"OSVGPU desktop paint", WS_POPUP, bounds.left + 40,
                        bounds.top + 40, 300, 200, NULL, NULL, instance, NULL);
    if (!window)
        return 3;
    HANDLE results = INVALID_HANDLE_VALUE;
    if (argc == 4)
        results = CreateFileW(argv[3], GENERIC_WRITE, FILE_SHARE_READ, NULL,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    int result = 3;
    if (argc < 4 || results != INVALID_HANDLE_VALUE) {
        paint_color = colors[0];
        TRACE("setup", ShowWindow, window, SW_SHOWNOACTIVATE);
        result = observe(window, selection.monitor, budget, start, results);
    }
    if (results != INVALID_HANDLE_VALUE)
        CloseHandle(results);
    else if (argc == 4)
        fputs("result_file_open_failed\n", stderr);
    if (result == 2)
        stage(start, "deadline_exceeded");
    stage(start, "cleanup");
    TRACE("cleanup", DestroyWindow, window);
    log_line("result=%d\n", result);
    return result;
}
