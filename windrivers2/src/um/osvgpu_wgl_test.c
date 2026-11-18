#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>

enum { width = 32, height = 16 };

static BOOL osvgpu_display_origin(POINT *origin)
{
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
                *origin = (POINT){mode.dmPosition.x, mode.dmPosition.y};
                printf("SelectedOsVgpuDisplay=%ls Position=%ld,%ld\n",
                       display.DeviceName, origin->x, origin->y);
                return TRUE;
            }
        }
    }
    fputs("No active OSVGPU output\n", stderr);
    return FALSE;
}

static int choose_format(HDC dc, BOOL generic, PIXELFORMATDESCRIPTOR *pfd)
{
    const DWORD required = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL |
                           (generic ? 0 : PFD_DOUBLEBUFFER);
    const int count = DescribePixelFormat(dc, 1, sizeof(*pfd), pfd);
    printf("PixelFormatCount=%d\n", count);
    for (int i = 1; i <= count; ++i) {
        if (DescribePixelFormat(dc, i, sizeof(*pfd), pfd) &&
            (pfd->dwFlags & required) == required &&
            !!(pfd->dwFlags & PFD_GENERIC_FORMAT) == generic &&
            !(pfd->dwFlags & (PFD_GENERIC_ACCELERATED | PFD_STEREO)) &&
            !(generic && (pfd->dwFlags & PFD_DOUBLEBUFFER)) &&
            pfd->iPixelType == PFD_TYPE_RGBA && pfd->cRedBits >= 8 &&
            pfd->cGreenBits >= 8 && pfd->cBlueBits >= 8 && (generic || pfd->cAlphaBits >= 8))
            return i;
    }
    fprintf(stderr, "No matching pixel format among %d formats, generic=%d\n",
            count, (int)generic);
    return 0;
}

static BOOL check_pixels(BOOL generic)
{
    const GLfloat colors[][4] = {{2,-1,-1,2}, {-1,2,-1,2}, {-1,-1,2,2}, {2,2,2,-1}};
    const GLubyte expected[][4] = {{255,0,0,255}, {0,255,0,255}, {0,0,255,255}, {255,255,255,0}};
    GLubyte pixels[height][width][4];
    const unsigned compare_bytes = generic ? 3 : 4;

    for (unsigned frame = 0; frame < ARRAYSIZE(colors); ++frame) {
        LARGE_INTEGER frequency, start, end;
        if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&start))
            return FALSE;
        glClearColor(colors[frame][0], colors[frame][1], colors[frame][2], colors[frame][3]);
        glClear(GL_COLOR_BUFFER_BIT);
        memset(pixels, 0x5a, sizeof(pixels));
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (!QueryPerformanceCounter(&end))
            return FALSE;
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR) {
            fprintf(stderr, "Frame %u GL error %#x, Win32 error %#lx\n",
                    frame, error, GetLastError());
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

static BOOL check_draw_and_swap(HWND wnd, HDC dc)
{
    const GLubyte green[4] = {0, 255, 0, 255}, black[4] = {0, 0, 0, 255};
    GLubyte pixels[height][width][4];
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glColor4f(0, 1, 0, 1);
    glVertex2f(-1, -1);
    glVertex2f(1, -1);
    glVertex2f(-1, 1);
    glEnd();
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR ||
        memcmp(pixels[height / 4][width / 4], green, sizeof(green)) ||
        memcmp(pixels[3 * height / 4][3 * width / 4], black, sizeof(black))) {
        fprintf(stderr, "Triangle readback failed, GL error %#x\n", error);
        return FALSE;
    }
    if (!SwapBuffers(dc)) {
        fprintf(stderr, "SwapBuffers failed, Win32 error %lu\n", GetLastError());
        return FALSE;
    }
    puts("Triangle readback and SwapBuffers passed");

    POINT inside = {width / 4, 3 * height / 4};
    POINT outside = {3 * width / 4, height / 4};
    if (!ClientToScreen(wnd, &inside) || !ClientToScreen(wnd, &outside))
        return FALSE;
    HDC screen = GetDC(NULL);
    if (!screen)
        return FALSE;
    COLORREF front_inside = CLR_INVALID, front_outside = CLR_INVALID;
    BOOL displayed = FALSE;
    for (unsigned attempt = 0; attempt != 40; ++attempt) {
        front_inside = GetPixel(screen, inside.x, inside.y);
        front_outside = GetPixel(screen, outside.x, outside.y);
        if (front_inside == RGB(0, 255, 0) && front_outside == RGB(0, 0, 0)) {
            displayed = TRUE;
            break;
        }
        Sleep(25);
    }
    ReleaseDC(NULL, screen);
    printf("Desktop triangle pixel=%#lx background=%#lx match=%d\n",
           front_inside, front_outside, (int)displayed);
    return displayed;
}

int main(int argc, char **argv)
{
    const BOOL generic = argc == 2 && strcmp(argv[1], "--generic") == 0;
    if (argc != 1 && !generic)
        return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    const HINSTANCE instance = GetModuleHandleW(NULL);
    const WNDCLASSW wc = {.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW,
                          .hInstance = instance, .lpszClassName = L"OSVGPU WGL fixture"};
    if (!RegisterClassW(&wc))
        return 1;
    POINT origin = {0, 0};
    if (!generic && !osvgpu_display_origin(&origin))
        return 1;
    HWND wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName,
                               L"OSVGPU WGL fixture", WS_POPUP,
                             origin.x, origin.y, width, height, NULL, NULL, instance, NULL);
    if (!wnd)
        return 1;
    ShowWindow(wnd, SW_SHOWNOACTIVATE);
    UpdateWindow(wnd);
    const HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd = {0};
    HGLRC rc = NULL;
    int result = 1;
    const int format = choose_format(dc, generic, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd))
        goto done;
    printf("PixelFormat=%d Flags=%#lx AlphaBits=%u PID=%lu\n",
           format, pfd.dwFlags, pfd.cAlphaBits, GetCurrentProcessId());
    SetLastError(ERROR_SUCCESS);
    rc = wglCreateContext(dc);
    if (!rc) {
        fputs("wglCreateContext failed\n", stderr);
        goto done;
    }
    SetLastError(ERROR_SUCCESS);
    if (!wglMakeCurrent(dc, rc)) {
        fputs("wglMakeCurrent failed\n", stderr);
        goto done;
    }
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    if (!vendor || !renderer || !version)
        goto done;
    printf("Vendor=%s\nRenderer=%s\nVersion=%s\n", vendor, renderer, version);
    if (strcmp(renderer, generic ? "GDI Generic" : "OSVGPU hardware ICD (D3D11 triangle)") != 0)
        goto done;
    if (!generic) {
        WCHAR path[MAX_PATH];
        HMODULE icd = GetModuleHandleW(L"osvgpu-gl-icd.dll");
        if (!icd || !GetModuleFileNameW(icd, path, ARRAYSIZE(path)))
            goto done;
        printf("ICD=%ls\n", path);
    }
    if (check_pixels(generic) && (generic || check_draw_and_swap(wnd, dc)))
        result = 0;
done:
    if (result)
        fprintf(stderr, "WGL test failed, Win32 error=%lu\n", GetLastError());
    if (rc) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(rc);
    }
    ReleaseDC(wnd, dc);
    DestroyWindow(wnd);
    return result;
}
