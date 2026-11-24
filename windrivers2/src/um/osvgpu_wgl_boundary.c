#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <wchar.h>

#include "osvgpu_wgl_boundary.h"

struct output {
    const WCHAR *name;
    MONITORINFOEXW info;
};

static BOOL CALLBACK find_output(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM data)
{
    struct output *output = (struct output *)data;
    MONITORINFOEXW info = {.cbSize = sizeof(info)};
    (void)dc;
    (void)rect;
    if (GetMonitorInfoW(monitor, (MONITORINFO *)&info) &&
        _wcsicmp(info.szDevice, output->name) == 0)
        output->info = info;
    return TRUE;
}

/* D3DKMT_OPENADAPTERFROMHDC and D3DKMT_CLOSEADAPTER from d3dkmthk.h.
 * The standalone MinGW probe uses the Win32 ABI without requiring the WDK. */
struct open_from_hdc {
    HDC hdc;
    UINT adapter;
    LUID luid;
    UINT source;
};

struct close_adapter {
    UINT adapter;
};

/* D3DKMT_QUERYADAPTERINFO and D3DKMT_OPENGLINFO from d3dkmthk.h. */
enum { KMTQAITYPE_UMOPENGLINFO = 2 };

struct query_adapter_info {
    UINT adapter;
    UINT type;
    void *data;
    UINT size;
};

struct opengl_info {
    WCHAR path[MAX_PATH];
    ULONG version;
    ULONG flags;
};

static void report_opengl_info(const char *label, HMODULE gdi, UINT adapter)
{
    LONG (WINAPI *query)(const struct query_adapter_info *) = NULL;
    const FARPROC proc = GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    memcpy(&query, &proc, sizeof(query));
    if (!query) {
        printf("%s UMOPENGLINFO unavailable\n", label);
        return;
    }

    struct opengl_info info = {0};
    const struct query_adapter_info request = {
        .adapter = adapter, .type = KMTQAITYPE_UMOPENGLINFO,
        .data = &info, .size = sizeof(info),
    };
    const LONG status = query(&request);
    printf("%s UMOPENGLINFO=0x%08lx", label, (unsigned long)status);
    if (status >= 0)
        printf(" ICDPath=%.*ls Version=%lu Flags=0x%08lx", MAX_PATH, info.path,
               info.version, info.flags);
    putchar('\n');
}

static void report_adapter(const char *label, HDC dc)
{
    const HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    LONG (WINAPI *open)(struct open_from_hdc *) = NULL;
    LONG (WINAPI *close)(const struct close_adapter *) = NULL;
    FARPROC proc = GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc");
    memcpy(&open, &proc, sizeof(open));
    proc = GetProcAddress(gdi, "D3DKMTCloseAdapter");
    memcpy(&close, &proc, sizeof(close));
    if (!dc || !open || !close) {
        printf("%s adapter query unavailable\n", label);
        return;
    }
    struct open_from_hdc query = {.hdc = dc};
    const LONG status = open(&query);
    printf("%s OpenAdapterFromHdc=0x%08lx", label, (unsigned long)status);
    if (status >= 0) {
        const struct close_adapter handle = {.adapter = query.adapter};
        printf(" LUID=%08lx:%08lx Source=%u",
               (unsigned long)query.luid.HighPart, query.luid.LowPart, query.source);
        putchar('\n');
        report_opengl_info(label, gdi, query.adapter);
        printf("%s CloseAdapter=0x%08lx\n", label, (unsigned long)close(&handle));
        return;
    }
    putchar('\n');
}

static bool generic(const PIXELFORMATDESCRIPTOR *pfd)
{
    return (pfd->dwFlags & PFD_GENERIC_FORMAT) != 0;
}

static bool accelerated(const PIXELFORMATDESCRIPTOR *pfd)
{
    return (pfd->dwFlags & PFD_GENERIC_ACCELERATED) != 0;
}

/* Enumerate only. A display DC has no window on which to set a pixel format. */
static int probe_formats(HDC dc, const char *label)
{
    printf("%s DescribeBegin ICDLoaded=%d\n", label,
           GetModuleHandleW(L"osvgpu-gl-icd.dll") != NULL);
    PIXELFORMATDESCRIPTOR pfd = {0};
    SetLastError(0);
    const int count = DescribePixelFormat(dc, 1, sizeof(pfd), &pfd);
    const DWORD error = GetLastError();
    printf("%s DescribeEnd FormatCount=%d Error=%lu ICDLoaded=%d\n", label,
           count, error, GetModuleHandleW(L"osvgpu-gl-icd.dll") != NULL);
    unsigned icd_formats = 0;
    for (int i = 1; i <= count; ++i) {
        SetLastError(0);
        if (!DescribePixelFormat(dc, i, sizeof(pfd), &pfd)) {
            printf("%s Format=%d DescribeError=%lu\n", label, i, GetLastError());
            return 1;
        }
        printf("%s Format=%d Flags=0x%08lx\n", label, i, pfd.dwFlags);
        if (!generic(&pfd) && !accelerated(&pfd) && (pfd.dwFlags & PFD_SUPPORT_OPENGL))
            ++icd_formats;
    }
    printf("%s NonGenericOpenGLFormats=%u\n", label, icd_formats);
    return icd_formats > 0 ? 0 : 1;
}

static int probe(HWND window, HDC dc, enum wgl_choice choice)
{
    const DWORD required = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    const PIXELFORMATDESCRIPTOR request = {
        .nSize = sizeof(request), .nVersion = 1, .iPixelType = PFD_TYPE_RGBA,
        .dwFlags = required | PFD_DOUBLEBUFFER, .cColorBits = 32, .cDepthBits = 24,
    };
    printf("WindowFromDCMatches=%d\n", WindowFromDC(dc) == window);
    report_adapter("WindowDC", dc);

    SetLastError(0);
    int selected = ChoosePixelFormat(dc, &request);
    printf("ChoosePixelFormat=%d Error=%lu\n", selected, GetLastError());
    SetLastError(0);
    PIXELFORMATDESCRIPTOR pfd = {0};
    const int count = DescribePixelFormat(dc, 1, sizeof(pfd), &pfd);
    const DWORD describe_error = GetLastError();
    printf("FormatCount=%d Error=%lu ICDLoaded=%d\n", count, describe_error,
           GetModuleHandleW(L"osvgpu-gl-icd.dll") != NULL);
    int explicit_format = 0;
    for (int i = 1; i <= count; ++i) {
        SetLastError(0);
        if (!DescribePixelFormat(dc, i, sizeof(pfd), &pfd)) {
            printf("Format=%d DescribeError=%lu\n", i, GetLastError());
            continue;
        }
        printf("Format=%d Flags=0x%08lx Type=%u Color=%u Alpha=%u Depth=%u Stencil=%u\n",
               i, pfd.dwFlags, pfd.iPixelType, pfd.cColorBits, pfd.cAlphaBits,
               pfd.cDepthBits, pfd.cStencilBits);
        if (!explicit_format &&
            wgl_candidate(choice, (pfd.dwFlags & required) == required &&
                          pfd.iPixelType == PFD_TYPE_RGBA && pfd.iLayerType == PFD_MAIN_PLANE &&
                          !(pfd.dwFlags & PFD_STEREO),
                          (pfd.dwFlags & PFD_DOUBLEBUFFER) != 0, generic(&pfd), accelerated(&pfd)))
            explicit_format = i;
    }
    if (choice != WGL_CHOOSE)
        selected = explicit_format;
    printf("Selected=%d\n", selected);
    if (!selected)
        return 1;

    SetLastError(0);
    if (!DescribePixelFormat(dc, selected, sizeof(pfd), &pfd)) {
        printf("SelectedDescribeError=%lu\n", GetLastError());
        return 1;
    }
    SetLastError(0);
    const BOOL set = SetPixelFormat(dc, selected, choice == WGL_CHOOSE ? &request : &pfd);
    printf("SetPixelFormat=%d Error=%lu\n", set, GetLastError());
    if (!set)
        return 1;
    SetLastError(0);
    const int current = GetPixelFormat(dc);
    printf("GetPixelFormat=%d Error=%lu\n", current, GetLastError());
    if (current != selected)
        return 1;

    SetLastError(0);
    HGLRC context = wglCreateContext(dc);
    printf("CreateContext=%d Error=%lu\n", context != NULL, GetLastError());
    if (!context)
        return 1;
    SetLastError(0);
    const BOOL bound = wglMakeCurrent(dc, context);
    printf("MakeCurrent=%d Error=%lu\n", bound, GetLastError());
    int result = 1;
    if (bound) {
        const char *renderer = (const char *)glGetString(GL_RENDERER);
        const char *vendor = (const char *)glGetString(GL_VENDOR);
        const char *version = (const char *)glGetString(GL_VERSION);
        HMODULE image;
        WCHAR path[32768];
        DWORD length = 0;
        if (renderer && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                          GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                          (LPCWSTR)renderer, &image))
            length = GetModuleFileNameW(image, path, ARRAYSIZE(path));
        const WCHAR *name = length && length < ARRAYSIZE(path) ? wcsrchr(path, L'\\') : NULL;
        const char *dispatch = wgl_dispatch(generic(&pfd), accelerated(&pfd), renderer,
                                           name && _wcsicmp(name + 1, L"osvgpu-gl-icd.dll") == 0);
        printf("Vendor=%s Renderer=%s Version=%s RendererImage=%ls ICDLoaded=%d Dispatch=%s\n",
               vendor ? vendor : "(null)", renderer ? renderer : "(null)",
               version ? version : "(null)", name ? path : L"(unresolved)",
               GetModuleHandleW(L"osvgpu-gl-icd.dll") != NULL, dispatch);
        const char *expected = choice == WGL_SOFTWARE ? "software" : "osvgpu";
        result = strcmp(dispatch, expected) != 0;
        wglMakeCurrent(NULL, NULL);
    }
    wglDeleteContext(context);
    return result;
}

int wmain(int argc, WCHAR **argv)
{
    enum wgl_choice choice;
    const bool display_formats = argc == 3 && wcscmp(argv[2], L"--display-formats") == 0;
    const bool window_formats = argc == 3 && wcscmp(argv[2], L"--window-formats") == 0;
    if (display_formats || window_formats || (argc == 3 && wcscmp(argv[2], L"--choose") == 0))
        choice = WGL_CHOOSE;
    else if (argc == 3 && wcscmp(argv[2], L"--icd") == 0)
        choice = WGL_ICD;
    else if (argc == 3 && wcscmp(argv[2], L"--generic") == 0)
        choice = WGL_SOFTWARE;
    else {
        fwprintf(stderr, L"Usage: %ls \\\\.\\DISPLAYn --choose|--icd|--generic|--display-formats|--window-formats\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    struct output output = {.name = argv[1]};
    if (!EnumDisplayMonitors(NULL, NULL, find_output, (LPARAM)&output) || !output.info.cbSize) {
        fprintf(stderr, "No active monitor for %ls\n", argv[1]);
        return 1;
    }
    if (display_formats) {
        const HDC named = CreateDCW(L"DISPLAY", output.info.szDevice, NULL, NULL);
        if (!named) {
            printf("CreateDC error=%lu\n", GetLastError());
            return 1;
        }
        printf("NamedDisplay=%ls Primary=%d\n", output.info.szDevice,
               !!(output.info.dwFlags & MONITORINFOF_PRIMARY));
        const int result = probe_formats(named, "NamedDisplayDC");
        report_adapter("NamedDisplayDC", named);
        DeleteDC(named);
        return result;
    }
    const RECT rect = output.info.rcMonitor;
    const WNDCLASSW wc = {.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW,
                          .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"OSVGPU WGL boundary"};
    if (!RegisterClassW(&wc)) {
        fprintf(stderr, "RegisterClassW error=%lu\n", GetLastError());
        return 1;
    }
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                                  wc.lpszClassName, WS_POPUP, rect.left, rect.top,
                                  32, 32, NULL, NULL, wc.hInstance, NULL);
    if (!window) {
        fprintf(stderr, "CreateWindowExW error=%lu\n", GetLastError());
        return 1;
    }
    ShowWindow(window, SW_SHOWNOACTIVATE);
    MONITORINFOEXW actual = {.cbSize = sizeof(actual)};
    int result = 1;
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), (MONITORINFO *)&actual) ||
        _wcsicmp(actual.szDevice, output.name) != 0) {
        fprintf(stderr, "Window is on %ls, requested %ls\n", actual.szDevice, output.name);
        goto done;
    }
    printf("WindowDisplay=%ls Primary=%d Origin=%ld,%ld\n", actual.szDevice,
           !!(actual.dwFlags & MONITORINFOF_PRIMARY), actual.rcMonitor.left, actual.rcMonitor.top);
    if (!window_formats) {
        HDC named = CreateDCW(actual.szDevice, NULL, NULL, NULL);
        report_adapter("NamedDisplayDC", named);
        if (named)
            DeleteDC(named);
    }
    HDC dc = GetDC(window);
    if (dc) {
        if (window_formats) {
            result = probe_formats(dc, "WindowDC");
            report_adapter("WindowDC", dc);
        } else {
            result = probe(window, dc, choice);
        }
        ReleaseDC(window, dc);
    } else {
        printf("GetDC error=%lu\n", GetLastError());
    }
done:
    DestroyWindow(window);
    return result;
}
