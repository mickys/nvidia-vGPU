#include "desktop_acquisition.h"
#include <dwmapi.h>
#include <math.h>

static void frame_fields(void)
{
    DWM_TIMING_INFO timing = {.cbSize = sizeof(timing)};
    HRESULT result = DwmGetCompositionTimingInfo(NULL, &timing);
    if (SUCCEEDED(result))
        printf(",\"frames\":\"%llu,%llu,%u,%u\"", (unsigned long long)timing.cFrame,
               (unsigned long long)timing.cRefresh, timing.rateRefresh.uiNumerator, timing.rateRefresh.uiDenominator);
    else
        printf(",\"frames\":\"hr=0x%08lx\"", (unsigned long)result);
}

static bool desktop_processes(DWORD foreground_pid, wchar_t *foreground)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W process = {.dwSize = sizeof(process)};
    bool start = false;
    const char *separator = "";
    printf(",\"dwm_pid\":[");
    for (BOOL have = Process32FirstW(snapshot, &process); have;
         have = Process32NextW(snapshot, &process)) {
        if (image_is(&process, L"dwm.exe")) {
            printf("%s%lu", separator, process.th32ProcessID);
            separator = ",";
        }
        if (foreground && process.th32ProcessID == foreground_pid)
            wcscpy(foreground, process.szExeFile);
        if (image_is(&process, L"StartMenuExperienceHost.exe"))
            start = true;
    }
    putchar(']');
    CloseHandle(snapshot);
    return start;
}

static void foreground_name(wchar_t *name)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    wchar_t path[MAX_PATH];
    DWORD size = MAX_PATH;
    name[0] = 0;
    if (process) {
        if (QueryFullProcessImageNameW(process, 0, path, &size)) {
            const wchar_t *base = wcsrchr(path, L'\\');
            wcscpy(name, base ? base + 1 : path);
        }
        CloseHandle(process);
    }
}

static void emit_displays(void)
{
    printf("{\"event\":\"displays\",\"utc\":%llu,\"attached\":[", utc_ms());
    const char *separator = "";
    for (DWORD i = 0; i < 8; ++i) {
        DISPLAY_DEVICEW device = {.cb = sizeof(device)};
        if (!EnumDisplayDevicesW(NULL, i, &device, 0))
            break;
        if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP))
            continue;
        wchar_t attached[256];
        swprintf(attached, 256, L"%ls|%ls|primary=%ls", device.DeviceName, device.DeviceString,
                 device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE ? L"True" : L"False");
        printf("%s", separator);
        json_string(attached);
        separator = ",";
    }
    puts("]}");
}

static double elapsed_ms(LARGE_INTEGER start, LARGE_INTEGER frequency)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (now.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;
}

static double ping(const wchar_t *window_class)
{
    HWND window = FindWindowW(window_class, NULL);
    if (!window)
        return -1;
    LARGE_INTEGER start, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    DWORD_PTR result;
    if (!SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &result))
        return -2;
    return elapsed_ms(start, frequency);
}

static void watch_desktop(unsigned seconds)
{
    ULONGLONG end = GetTickCount64() + seconds * 1000;
    do {
        BOOL composition = FALSE;
        DwmIsCompositionEnabled(&composition);
        double tray = ping(L"Shell_TrayWnd"), progman = ping(L"Progman");
        wchar_t foreground[MAX_PATH] = L"";
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        printf("{\"event\":\"sample\",\"utc\":%llu,\"tray_ms\":%.1f,\"progman_ms\":%.1f,\"composition\":%s",
               utc_ms(), tray, progman, composition ? "true" : "false");
        bool start = desktop_processes(pid, foreground);
        frame_fields();
        printf(",\"start_host\":%s,\"foreground\":", start ? "true" : "false");
        json_string(foreground);
        puts("}");
        Sleep(500);
    } while (GetTickCount64() < end);
}

static void phase(const char *name, const char *edge)
{
    printf("{\"event\":\"phase\",\"utc\":%llu,\"name\":\"%s\",\"edge\":\"%s\"", utc_ms(), name, edge);
    desktop_processes(0, NULL);
    frame_fields();
    puts("}");
}

static int gap_order(const void *left, const void *right)
{
    double a = *(const double *)left, b = *(const double *)right;
    return (a > b) - (a < b);
}

static bool drag(unsigned seconds)
{
    HWND window = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"desktop-baseline drag",
                                  WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 480, 320,
                                  NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!window)
        return false;
    Sleep(2000);
    phase("drag", "begin");
    double gaps[1876];
    size_t count = 0;
    LARGE_INTEGER start, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    double last = 0, now = 0;
    do {
        double angle = now * 0.0025;
        if (!SetWindowPos(window, NULL, (int)(160 + 140 * cos(angle)), (int)(120 + 100 * sin(angle)),
                          0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER)) {
            DestroyWindow(window);
            return false;
        }
        MSG message;
        while (PeekMessageW(&message, window, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        now = elapsed_ms(start, frequency);
        gaps[count++] = now - last;
        last = now;
        Sleep(8);
        now = elapsed_ms(start, frequency);
    } while (now < seconds * 1000 && count < sizeof(gaps) / sizeof(*gaps));
    phase("drag", "end");
    qsort(gaps, count, sizeof(*gaps), gap_order);
    printf("{\"event\":\"drag\",\"utc\":%llu,\"moves\":%zu,\"seconds\":%.2f,"
           "\"move_gap_ms_p50\":%.1f,\"move_gap_ms_p95\":%.1f,\"move_gap_ms_max\":%.1f}\n",
           utc_ms(), count, now / 1000.0, gaps[count / 2], gaps[(count - 1) * 95 / 100], gaps[count - 1]);
    DestroyWindow(window);
    return true;
}

static bool tap(WORD key)
{
    INPUT input[2] = {{.type = INPUT_KEYBOARD, .ki = {.wVk = key}},
                      {.type = INPUT_KEYBOARD, .ki = {.wVk = key, .dwFlags = KEYEVENTF_KEYUP}}};
    return SendInput(2, input, sizeof(*input)) == 2;
}

static bool start_cycles(unsigned cycles)
{
    phase("start", "begin");
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    for (unsigned cycle = 0; cycle < cycles; ++cycle) {
        wchar_t before[MAX_PATH], after[MAX_PATH];
        foreground_name(before);
        if (!tap(VK_LWIN))
            return false;
        LARGE_INTEGER start;
        QueryPerformanceCounter(&start);
        double latency = -1;
        do {
            foreground_name(after);
            if (!_wcsicmp(after, L"StartMenuExperienceHost.exe") || !_wcsicmp(after, L"SearchHost.exe")) {
                latency = elapsed_ms(start, frequency);
                break;
            }
            Sleep(5);
        } while (elapsed_ms(start, frequency) < 5000);
        printf("{\"event\":\"start_open\",\"utc\":%llu,\"cycle\":%u,\"latency_ms\":%.1f,\"before\":",
               utc_ms(), cycle, latency);
        json_string(before);
        printf(",\"after\":");
        json_string(after);
        puts("}");
        Sleep(1500);
        if (!tap(VK_ESCAPE))
            return false;
        Sleep(1500);
    }
    phase("start", "end");
    return true;
}

int wmain(int argc, wchar_t **argv)
{
    bool watch = argc == 3 && !wcscmp(argv[1], L"watch");
    unsigned seconds, idle, drag_seconds, cycles;
    if (watch ? !positive_arg(argv[2], 150, &seconds)
              : argc != 5 || wcscmp(argv[1], L"load") || !positive_arg(argv[2], 30, &idle) ||
                !positive_arg(argv[3], 15, &drag_seconds) || !positive_arg(argv[4], 8, &cycles))
        return 2;

    setvbuf(stdout, NULL, _IONBF, 0);
    printf("{\"event\":\"probe_start\",\"utc\":%llu,\"mode\":\"%s\"}\n", utc_ms(), watch ? "watch" : "load");
    emit_displays();
    if (watch) {
        watch_desktop(seconds);
    } else {
        phase("idle", "begin");
        Sleep(idle * 1000);
        phase("idle", "end");
        if (!drag(drag_seconds))
            return 1;
        Sleep(2000);
        if (!start_cycles(cycles))
            return 1;
    }
    printf("{\"event\":\"probe_end\",\"utc\":%llu}\n", utc_ms());
    return 0;
}
