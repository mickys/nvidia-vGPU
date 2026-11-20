#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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

static unsigned long argb(COLORREF pixel)
{
    return 0xff000000UL | ((unsigned long)GetRValue(pixel) << 16) |
           ((unsigned long)GetGValue(pixel) << 8) | GetBValue(pixel);
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_PAINT) {
        PAINTSTRUCT paint = {0};
        HDC dc = BeginPaint(window, &paint);
        BOOL filled = FALSE;
        if (dc) {
            HBRUSH brush = (HBRUSH)GetStockObject(DC_BRUSH);
            filled = SetDCBrushColor(dc, background) != CLR_INVALID &&
                FillRect(dc, &paint.rcPaint, brush) &&
                SetDCBrushColor(dc, paint_color) != CLR_INVALID &&
                FillRect(dc, &patch, brush);
        }
        BOOL ended = EndPaint(window, &paint);
        if (filled && ended && dc && GdiFlush() &&
            PtInRect(&paint.rcPaint, sample) && PtInRect(&paint.rcPaint, guard))
            completed = requested;
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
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
    if (GetMonitorInfoW(monitor, (MONITORINFO *)&info) &&
        (selection->name ? !_wcsicmp(info.szDevice, selection->name) :
         (info.dwFlags & MONITORINFOF_PRIMARY) != 0)) {
        selection->info = info;
        selection->monitor = monitor;
    }
    return TRUE;
}

static void stage(ULONGLONG start, const char *name)
{
    printf("frame=%u elapsed_ms=%llu stage=%s\n", requested,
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
        DWORD wait = MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)(until - elapsed),
                                                 QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (wait == WAIT_FAILED)
            return FALSE;

        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&message);
            if (GetTickCount64() - start >= until)
                break;
        }
    }
}

static int observe(HWND window, HMONITOR monitor, DWORD budget, ULONGLONG start)
{
    BOOL all_match = TRUE;
    for (unsigned i = 0; i < ARRAYSIZE(colors); ++i) {
        MSG message;
        if (GetTickCount64() - start >= budget)
            return 2;
        while (PeekMessageW(&message, window, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&message);
            if (GetTickCount64() - start >= budget)
                return 2;
        }

        requested = i + 1;
        paint_color = colors[i];
        stage(start, "paint");
        if (!InvalidateRect(window, NULL, FALSE) || !UpdateWindow(window) ||
            completed != requested || GetUpdateRect(window, NULL, FALSE)) {
            printf("paint_incomplete requested=%u completed=%u\n", requested, completed);
            return 1;
        }
        stage(start, "paint_complete");

        POINT screen = sample, screen_guard = guard;
        if (!ClientToScreen(window, &screen) || !ClientToScreen(window, &screen_guard))
            return 1;
        POINT roundtrip = screen;
        if (!ScreenToClient(window, &roundtrip) ||
            roundtrip.x != sample.x || roundtrip.y != sample.y)
            return 1;

        if (GetTickCount64() - start >= budget)
            return 2;
        stage(start, "client_read");
        HDC dc = GetDC(window);
        COLORREF client = dc ? GetPixel(dc, sample.x, sample.y) : CLR_INVALID;
        COLORREF client_guard = dc ? GetPixel(dc, guard.x, guard.y) : CLR_INVALID;
        if (dc)
            ReleaseDC(window, dc);
        printf("frame=%u client_colorref=%08lX client_guard=%08lX\n",
               requested, (unsigned long)client, (unsigned long)client_guard);

        stage(start, "desktop_settle");
        if (!settle_desktop(start, budget))
            return GetTickCount64() - start >= budget ? 2 : 1;

        stage(start, "desktop_read");
        HWND hit = WindowFromPoint(screen);
        DWORD pid = 0;
        GetWindowThreadProcessId(hit, &pid);
        BOOL owned = hit == window && pid == GetCurrentProcessId() &&
            WindowFromPoint(screen_guard) == window &&
            MonitorFromPoint(screen, MONITOR_DEFAULTTONULL) == monitor &&
            MonitorFromPoint(screen_guard, MONITOR_DEFAULTTONULL) == monitor;
        dc = GetDC(NULL);
        COLORREF desktop = dc ? GetPixel(dc, screen.x, screen.y) : CLR_INVALID;
        COLORREF desktop_guard = dc ? GetPixel(dc, screen_guard.x, screen_guard.y) : CLR_INVALID;
        if (dc)
            ReleaseDC(NULL, dc);
        BOOL match = owned && client == paint_color && client_guard == background &&
            desktop == paint_color && desktop_guard == background;
        printf("frame=%u client_xy=%ld,%ld screen_xy=%ld,%ld guard_xy=%ld,%ld"
               " hwnd=%p hit=%p pid=%lu observer_pid=%lu owned=%d"
               " expected_argb=%08lX desktop_colorref=%08lX"
               " desktop_argb=%08lX desktop_guard=%08lX"
               " expected_guard=%08lX match=%d\n",
               requested, sample.x, sample.y, screen.x, screen.y, screen_guard.x,
               screen_guard.y, (void *)window, (void *)hit, (unsigned long)pid,
               (unsigned long)GetCurrentProcessId(), owned, argb(paint_color),
               (unsigned long)desktop,
               desktop == CLR_INVALID ? (unsigned long)CLR_INVALID : argb(desktop),
               (unsigned long)desktop_guard,
               (unsigned long)background, match);
        if (GetTickCount64() - start >= budget)
            return 2;
        all_match = all_match && match;
    }
    return all_match ? 0 : 1;
}

int wmain(int argc, wchar_t **argv)
{
    DWORD budget = 5000;
    if (argc == 3) {
        wchar_t *end;
        unsigned long value = wcstoul(argv[2], &end, 10);
        if (argv[2][0] < L'0' || argv[2][0] > L'9' || *end || value < 1 || value > 60000)
            return 3;
        budget = value;
    } else if (argc > 3) {
        return 3;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    ULONGLONG start = GetTickCount64();
    stage(start, "setup");
    if (!SetProcessDPIAware() && !IsProcessDPIAware())
        return 3;
    struct display_selection selection = {.name = argc > 1 ? argv[1] : NULL};
    if (!EnumDisplayMonitors(NULL, NULL, select_display, (LPARAM)&selection) ||
        !selection.monitor) {
        puts("display_unavailable");
        return 3;
    }
    RECT bounds = selection.info.rcMonitor;
    printf("display=%ls bounds=%ld,%ld,%ld,%ld budget_ms=%lu\n", selection.info.szDevice,
           bounds.left, bounds.top, bounds.right, bounds.bottom, (unsigned long)budget);

    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .hInstance = instance,
                     .lpszClassName = L"OSVGPUDesktopPaint"};
    if (bounds.right - bounds.left < 340 || bounds.bottom - bounds.top < 240 ||
        !RegisterClassW(&cls))
        return 3;
    HWND window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"OSVGPU desktop paint",
                                  WS_POPUP, bounds.left + 40, bounds.top + 40, 300, 200,
                                  NULL, NULL, instance, NULL);
    if (!window)
        return 3;
    paint_color = colors[0];
    ShowWindow(window, SW_SHOWNOACTIVATE);
    int result = observe(window, selection.monitor, budget, start);
    if (result == 2)
        stage(start, "deadline_exceeded");
    stage(start, "cleanup");
    DestroyWindow(window);
    printf("result=%d\n", result);
    return result;
}
