#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_gl_icd_abi.h"

enum { width = 32, height = 16 };

struct gl_calls {
    void (APIENTRY *clear_color)(GLclampf, GLclampf, GLclampf, GLclampf);
    void (APIENTRY *clear)(GLbitfield);
    void (APIENTRY *read_pixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *);
    GLenum (APIENTRY *get_error)(void);
    const GLubyte *(APIENTRY *get_string)(GLenum);
};

struct direct_icd {
    HMODULE module;
    HANDLE context;
    BOOL (APIENTRY *release)(HANDLE);
    BOOL (APIENTRY *destroy)(HANDLE);
};

static BOOL start_direct_icd(struct direct_icd *icd, HDC dc, struct gl_calls *gl)
{
    /* Diagnostic only. Normal application mode always uses the system WGL loader. */
    icd->module = LoadLibraryExW(L"osvgpu-gl-icd.dll", NULL,
                                 LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                                 LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!icd->module)
        return FALSE;
    HANDLE (APIENTRY *create)(HDC) = (void *)GetProcAddress(icd->module, "DrvCreateContext");
    const osvgpu_gl_dispatch *(APIENTRY *bind)(HDC, HANDLE, osvgpu_gl_set_dispatch) =
        (void *)GetProcAddress(icd->module, "DrvSetContext");
    icd->release = (void *)GetProcAddress(icd->module, "DrvReleaseContext");
    icd->destroy = (void *)GetProcAddress(icd->module, "DrvDeleteContext");
    if (!create || !bind || !icd->release || !icd->destroy)
        return FALSE;
    icd->context = create(dc);
    if (!icd->context)
        return FALSE;
    const osvgpu_gl_dispatch *table = bind(dc, icd->context, NULL);
    if (!table || table->count != ARRAYSIZE(table->slots))
        return FALSE;
    gl->clear_color = (void *)table->slots[OSVGPU_GL_CLEAR_COLOR];
    gl->clear = (void *)table->slots[OSVGPU_GL_CLEAR];
    gl->read_pixels = (void *)table->slots[OSVGPU_GL_READ_PIXELS];
    gl->get_error = (void *)table->slots[OSVGPU_GL_GET_ERROR];
    gl->get_string = (void *)table->slots[OSVGPU_GL_GET_STRING];
    return TRUE;
}

static POINT display_origin(void)
{
    POINT origin = {0, 0};
    for (DWORD i = 0; ; ++i) {
        DISPLAY_DEVICEW display = {0};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(NULL, i, &display, 0))
            break;
        printf("Display=%ls Description=%ls Flags=%#lx\n",
               display.DeviceName, display.DeviceString, display.StateFlags);
        if ((display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
            wcsstr(display.DeviceString, L"Open Source vGPU")) {
            DEVMODEW mode = {0};
            mode.dmSize = sizeof(mode);
            if (EnumDisplaySettingsExW(display.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0)) {
                origin = (POINT){mode.dmPosition.x, mode.dmPosition.y};
                printf("SelectedOsVgpuDisplay=%ls Position=%ld,%ld\n",
                       display.DeviceName, origin.x, origin.y);
            }
        }
    }
    return origin;
}

static int choose_format(HDC dc, BOOL generic, PIXELFORMATDESCRIPTOR *pfd)
{
    const DWORD required = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    const int count = DescribePixelFormat(dc, 1, sizeof(*pfd), pfd);
    for (int i = 1; i <= count; ++i) {
        if (DescribePixelFormat(dc, i, sizeof(*pfd), pfd) &&
            (pfd->dwFlags & required) == required &&
            !!(pfd->dwFlags & PFD_GENERIC_FORMAT) == generic &&
            !(pfd->dwFlags & (PFD_GENERIC_ACCELERATED | PFD_DOUBLEBUFFER | PFD_STEREO)) &&
            pfd->iPixelType == PFD_TYPE_RGBA && pfd->cRedBits >= 8 &&
            pfd->cGreenBits >= 8 && pfd->cBlueBits >= 8 && (generic || pfd->cAlphaBits >= 8))
            return i;
    }
    fprintf(stderr, "No matching pixel format among %d formats, generic=%d\n",
            count, (int)generic);
    return 0;
}

static BOOL check_pixels(const struct gl_calls *gl, BOOL generic)
{
    const GLfloat colors[][4] = {{2,-1,-1,2}, {-1,2,-1,2}, {-1,-1,2,2}, {2,2,2,-1}};
    const GLubyte expected[][4] = {{255,0,0,255}, {0,255,0,255}, {0,0,255,255}, {255,255,255,0}};
    GLubyte pixels[height][width][4];
    const unsigned compare_bytes = generic ? 3 : 4;

    for (unsigned frame = 0; frame < ARRAYSIZE(colors); ++frame) {
        LARGE_INTEGER frequency, start, end;
        if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&start))
            return FALSE;
        gl->clear_color(colors[frame][0], colors[frame][1], colors[frame][2], colors[frame][3]);
        gl->clear(GL_COLOR_BUFFER_BIT);
        memset(pixels, 0x5a, sizeof(pixels));
        gl->read_pixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (!QueryPerformanceCounter(&end))
            return FALSE;
        const GLenum error = gl->get_error();
        if (error != GL_NO_ERROR) {
            fprintf(stderr, "Frame %u GL error %#x\n", frame, error);
            return FALSE;
        }
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const GLubyte *actual = pixels[y][x];
                if (memcmp(actual, expected[frame], compare_bytes) != 0) {
                    fprintf(stderr, "Frame %u pixel (%u,%u) got %02x%02x%02x%02x\n",
                            frame, x, y, actual[0], actual[1], actual[2], actual[3]);
                    return FALSE;
                }
            }
        }
        printf("Frame=%u RGBA=%02x%02x%02x%02x Exact=%u Channels=%u ClearReadMs=%.3f\n",
               frame, pixels[0][0][0], pixels[0][0][1], pixels[0][0][2],
               pixels[0][0][3], width * height, compare_bytes,
               1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart);
    }
    return TRUE;
}

int main(int argc, char **argv)
{
    const BOOL generic = argc == 2 && strcmp(argv[1], "--generic") == 0;
    const BOOL direct = argc == 2 && strcmp(argv[1], "--direct-icd") == 0;
    if (argc != 1 && !generic && !direct)
        return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    const HINSTANCE instance = GetModuleHandleW(NULL);
    const WNDCLASSW wc = {.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW,
                          .hInstance = instance, .lpszClassName = L"OSVGPU WGL fixture"};
    if (!RegisterClassW(&wc))
        return 1;
    const POINT origin = generic ? (POINT){0, 0} : display_origin();
    HWND wnd = CreateWindowW(wc.lpszClassName, L"OSVGPU WGL fixture", WS_POPUP,
                             origin.x, origin.y, width, height, NULL, NULL, instance, NULL);
    if (!wnd)
        return 1;
    ShowWindow(wnd, SW_SHOWNOACTIVATE);
    UpdateWindow(wnd);
    const HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd = {0};
    HGLRC rc = NULL;
    struct direct_icd icd = {0};
    struct gl_calls gl = {glClearColor, glClear, glReadPixels, glGetError, glGetString};
    int result = 1;
    if (direct) {
        printf("DirectICD=1 PID=%lu\n", GetCurrentProcessId());
        if (!start_direct_icd(&icd, dc, &gl))
            goto done;
    } else {
        const int format = choose_format(dc, generic, &pfd);
        if (!format || !SetPixelFormat(dc, format, &pfd))
            goto done;
        printf("PixelFormat=%d Flags=%#lx AlphaBits=%u PID=%lu\n",
               format, pfd.dwFlags, pfd.cAlphaBits, GetCurrentProcessId());
        rc = wglCreateContext(dc);
        if (!rc || !wglMakeCurrent(dc, rc))
            goto done;
    }
    const char *vendor = (const char *)gl.get_string(GL_VENDOR);
    const char *renderer = (const char *)gl.get_string(GL_RENDERER);
    const char *version = (const char *)gl.get_string(GL_VERSION);
    if (!vendor || !renderer || !version)
        goto done;
    printf("Vendor=%s\nRenderer=%s\nVersion=%s\n", vendor, renderer, version);
    if (strcmp(renderer, generic ? "GDI Generic" : "OSVGPU hardware ICD (D3D11 clear-only)") != 0)
        goto done;
    if (!generic) {
        WCHAR path[MAX_PATH];
        HMODULE icd = GetModuleHandleW(L"osvgpu-gl-icd.dll");
        if (!icd || !GetModuleFileNameW(icd, path, ARRAYSIZE(path)))
            goto done;
        printf("ICD=%ls\n", path);
    }
    if (check_pixels(&gl, generic))
        result = 0;
done:
    if (result)
        fprintf(stderr, "WGL test failed, Win32 error=%lu\n", GetLastError());
    if (rc) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(rc);
    }
    if (icd.context) {
        icd.release(icd.context);
        icd.destroy(icd.context);
    }
    if (icd.module)
        FreeLibrary(icd.module);
    ReleaseDC(wnd, dc);
    DestroyWindow(wnd);
    return result;
}
