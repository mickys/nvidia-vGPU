#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum { width = 32, height = 16 };

static BOOL resize_callback_armed;
static BOOL resize_callback_seen;
static BOOL resize_callback_dispatched;

static LRESULT CALLBACK fixture_wndproc(HWND wnd, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_SIZE && resize_callback_armed) {
        RECT client = {0};
        GLint before[4] = {0};
        GLubyte pixel[4] = {0};
        const GLubyte expected[4] = {0, 255, 0, 255};
        resize_callback_seen = TRUE;
        glGetIntegerv(GL_VIEWPORT, before);
        if (GetClientRect(wnd, &client) && before[2] == width &&
            before[3] == height && client.right == width * 2 &&
            client.bottom == height * 2 && LOWORD(lp) == width * 2 &&
            HIWORD(lp) == height * 2) {
            glViewport(0, 0, client.right, client.bottom);
            glClearColor(0, 1, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glReadPixels(client.right - 1, client.bottom - 1, 1, 1,
                         GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            const GLenum error = glGetError();
            resize_callback_dispatched = TRUE;
            printf("ResizeCallback GLerror=%#x ExactPixel=%d\n", error,
                   error == GL_NO_ERROR && memcmp(pixel, expected, sizeof(pixel)) == 0);
        }
        printf("ResizeCallback Old=%dx%d New=%ldx%ld Pixel=%02x%02x%02x%02x Dispatched=%d\n",
               before[2], before[3], client.right, client.bottom,
               pixel[0], pixel[1], pixel[2], pixel[3], resize_callback_dispatched);
    }
    return DefWindowProcW(wnd, message, wp, lp);
}

static BOOL win32_failure(const char *operation, DWORD error)
{
    fprintf(stderr, "%s failed, Win32 error=%lu (%#lx)\n", operation, error, error);
    return FALSE;
}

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
            pfd->cGreenBits >= 8 && pfd->cBlueBits >= 8 && (generic || (pfd->cAlphaBits >= 8 && pfd->cDepthBits == 0)))
            return i;
    }
    fprintf(stderr, "No matching pixel format among %d formats, generic=%d\n",
            count, (int)generic);
    return 0;
}

static int choose_gdi_format(HDC dc, PIXELFORMATDESCRIPTOR *pfd, BOOL depth)
{
    // Use Mesa wglgears 8.4.0's request verbatim in depth mode.
    // GDI can prefer a depth buffer even when cDepthBits is zero.
    const PIXELFORMATDESCRIPTOR request = {
        .nSize = sizeof(request), .nVersion = 1,
        .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL |
                   PFD_DOUBLEBUFFER | (depth ? 0 : PFD_DEPTH_DONTCARE),
        .iPixelType = PFD_TYPE_RGBA, .cColorBits = 24,
        .cAlphaBits = depth ? 0 : 8, .cDepthBits = depth ? 16 : 0,
        .iLayerType = PFD_MAIN_PLANE,
    };
    SetLastError(ERROR_SUCCESS);
    const int format = ChoosePixelFormat(dc, &request);
    if (!format)
        return win32_failure("ChoosePixelFormat", GetLastError());
    printf("ChoosePixelFormat=%d RequestFlags=%#lx ColorBits=%u AlphaBits=%u DepthBits=%u\n",
           format, request.dwFlags, request.cColorBits, request.cAlphaBits, request.cDepthBits);
    SetLastError(ERROR_SUCCESS);
    if (!DescribePixelFormat(dc, format, sizeof(*pfd), pfd))
        return win32_failure("DescribePixelFormat", GetLastError());
    printf("ReturnedFlags=%#lx ColorBits=%u AlphaBits=%u DepthBits=%u StencilBits=%u\n",
           pfd->dwFlags, pfd->cColorBits, pfd->cAlphaBits, pfd->cDepthBits, pfd->cStencilBits);
    return format;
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
        SetLastError(ERROR_SUCCESS);
        glClearColor(colors[frame][0], colors[frame][1], colors[frame][2], colors[frame][3]);
        glClear(GL_COLOR_BUFFER_BIT);
        memset(pixels, 0x5a, sizeof(pixels));
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        const DWORD diagnostic = GetLastError();
        if (!QueryPerformanceCounter(&end))
            return FALSE;
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR) {
            fprintf(stderr, "Frame %u glReadPixels sequence failed, GL error %#x, Win32 diagnostic=%#lx\n",
                    frame, error, diagnostic);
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

static void draw_frame(const GLubyte color[4], GLenum primitive)
{
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(primitive);
    glColor3f(color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f);
    glVertex2f(-1, -1);
    glColor3ub(color[0], color[1], color[2]);
    glVertex3f(1, -1, -0.5f);
    if (primitive == GL_TRIANGLE_STRIP)
        glVertex2f(-1, 0);
    if (primitive == GL_TRIANGLE_FAN)
        glVertex2f(0, 0);
    glColor4ub(color[0], color[1], color[2], color[3]);
    glVertex4f(-2, 2, -1, 2);
    glEnd();
}

static BOOL check_viewport(void)
{
    const GLubyte green[4] = {0, 255, 0, 255}, black[4] = {0, 0, 0, 255};
    GLubyte pixels[height][width][4];
    glViewport(2, 1, width / 2, height / 2);
    glViewport(0, 0, -1, height);
    if (glGetError() != GL_INVALID_VALUE)
        return FALSE;
    GLint actual[4] = {0};
    glGetIntegerv(GL_VIEWPORT, actual);
    if (glGetError() != GL_NO_ERROR || actual[0] != 2 || actual[1] != 1 ||
        actual[2] != width / 2 || actual[3] != height / 2)
        return FALSE;
    draw_frame(green, GL_TRIANGLES);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glViewport(0, 0, width, height);
    if (glGetError() != GL_NO_ERROR ||
        memcmp(pixels[2][4], green, sizeof(green)) ||
        memcmp(pixels[2][20], black, sizeof(black)) ||
        memcmp(pixels[11][4], black, sizeof(black))) {
        fputs("Offset viewport readback failed\n", stderr);
        return FALSE;
    }
    return TRUE;
}

static BOOL check_initial_state(BOOL with_depth)
{
    GLint viewport[4] = {0}, alpha = 0, depth = -1, doublebuffer = 0;
    GLboolean boolean_viewport[4] = {2, 2, 2, 2};
    GLboolean boolean_doublebuffer = 2, boolean_depth = 2;
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_ALPHA_BITS, &alpha);
    glGetIntegerv(GL_DEPTH_BITS, &depth);
    glGetIntegerv(GL_DOUBLEBUFFER, &doublebuffer);
    glGetBooleanv(GL_VIEWPORT, boolean_viewport);
    glGetBooleanv(GL_DOUBLEBUFFER, &boolean_doublebuffer);
    glGetBooleanv(GL_DEPTH_BITS, &boolean_depth);
    return glGetError() == GL_NO_ERROR && viewport[0] == 0 && viewport[1] == 0 &&
        viewport[2] == width && viewport[3] == height && alpha == 8 && depth == (with_depth ? 16 : 0) &&
        doublebuffer == GL_TRUE && boolean_doublebuffer == GL_TRUE &&
        boolean_depth == (with_depth ? GL_TRUE : GL_FALSE) &&
        boolean_viewport[0] == GL_FALSE && boolean_viewport[1] == GL_FALSE &&
        boolean_viewport[2] == GL_TRUE && boolean_viewport[3] == GL_TRUE;
}

static BOOL check_normal_dispatch(void)
{
    GLfloat actual[3];
#define CHECK_NORMAL(x, y, z) do { \
    glGetFloatv(GL_CURRENT_NORMAL, actual); \
    if (glGetError() != GL_NO_ERROR || actual[0] != (GLfloat)(x) || \
        actual[1] != (GLfloat)(y) || actual[2] != (GLfloat)(z)) \
        return FALSE; \
} while (0)
    const GLbyte b[3] = {-128, 0, 127};
    GLshort s[3] = {-32768, 0, 32767};
    const GLint i[3] = {INT_MIN, 0, INT_MAX};
    const GLdouble d[3] = {-0.25, 0.5, 1};
    const GLfloat f[3] = {0.25f, -0.5f, 1};
    glNormal3b(b[0], b[1], b[2]); CHECK_NORMAL(-1, 1.0 / 255, 1);
    glNormal3bv(b); CHECK_NORMAL(-1, 1.0 / 255, 1);
    glNormal3s(s[0], s[1], s[2]); CHECK_NORMAL(-1, 1.0 / 65535, 1);
    glNormal3sv(s); CHECK_NORMAL(-1, 1.0 / 65535, 1);
    glNormal3i(i[0], i[1], i[2]); CHECK_NORMAL(-1, 1.0 / 4294967295, 1);
    glNormal3iv(i); CHECK_NORMAL(-1, 1.0 / 4294967295, 1);
    glNormal3b(64, -64, 1); CHECK_NORMAL(129.0 / 255, -127.0 / 255, 3.0 / 255);
    glNormal3s(16384, -16384, 1); CHECK_NORMAL(32769.0 / 65535, -32767.0 / 65535, 3.0 / 65535);
    glNormal3i(1073741824, -1073741824, 1); CHECK_NORMAL(2147483649.0 / 4294967295, -2147483647.0 / 4294967295, 3.0 / 4294967295);
    glNormal3d(d[0], d[1], d[2]); CHECK_NORMAL(-0.25f, 0.5f, 1);
    glNormal3dv(d); CHECK_NORMAL(-0.25f, 0.5f, 1);
    glNormal3f(f[0], f[1], f[2]); CHECK_NORMAL(0.25f, -0.5f, 1);
    glNormal3fv(f); CHECK_NORMAL(0.25f, -0.5f, 1);
    glNewList(103, GL_COMPILE);
    glNormal3sv(s);
    glEndList();
    s[0] = s[1] = s[2] = 0;
    glNormal3f(0, 0, 1);
    CHECK_NORMAL(0, 0, 1);
    glCallList(103);
    CHECK_NORMAL(-1, 1.0 / 65535, 1);
    glDeleteLists(103, 1);
    return glGetError() == GL_NO_ERROR;
#undef CHECK_NORMAL
}

static BOOL check_color_state(void)
{
    const GLfloat expected_current[] = {-1, 0.25f, 2, 0.5f};
    const GLdouble expected_clear[] = {0, 0.25, 1, 0.5};
    GLfloat current[4] = {0};
    GLdouble clear[4] = {0};

    glColor4f(-1, 0.25f, 2, 0.5f);
    glClearColor(-1, 0.25f, 2, 0.5f);
    glGetFloatv(GL_CURRENT_COLOR, current);
    glGetDoublev(GL_COLOR_CLEAR_VALUE, clear);
    glColor4f(1, 1, 1, 1);
    glClearColor(0, 0, 0, 0);

    if (glGetError() != GL_NO_ERROR ||
        memcmp(current, expected_current, sizeof(current)) ||
        memcmp(clear, expected_clear, sizeof(clear))) {
        fputs("Color state query failed\n", stderr);
        return FALSE;
    }
    return TRUE;
}

static BOOL check_pixel_pack(void)
{
    static const struct {
        GLint alignment;
        GLenum format;
        unsigned components;
        unsigned second_row;
    } cases[] = {
        {1, GL_RGB, 3, 3},
        {2, GL_RGB, 3, 4},
        {4, GL_RGB, 3, 4},
        {8, GL_RGB, 3, 8},
        {8, GL_RGBA, 4, 8},
    };
    const GLubyte magenta[] = {255, 0, 255, 255};
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    for (unsigned i = 0; i < ARRAYSIZE(cases); ++i) {
        GLubyte actual[16], expected[16];
        GLint alignment = 0;
        memset(actual, 0x5a, sizeof(actual));
        memset(expected, 0x5a, sizeof(expected));
        memcpy(expected, magenta, cases[i].components);
        memcpy(expected + cases[i].second_row, magenta, cases[i].components);
        glPixelStorei(GL_PACK_ALIGNMENT, cases[i].alignment);
        glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
        glReadPixels(0, 0, 1, 2, cases[i].format, GL_UNSIGNED_BYTE, actual);
        if (glGetError() != GL_NO_ERROR || alignment != cases[i].alignment ||
            memcmp(actual, expected, sizeof(actual))) {
            fprintf(stderr, "Pixel pack check failed for format %#x, alignment %d\n",
                    cases[i].format, cases[i].alignment);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            return FALSE;
        }
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 3);
    glPixelStorei(GL_PACK_SKIP_ROWS, 1);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 1);
    GLubyte offset_pixels[32], expected_offset[32];
    memset(offset_pixels, 0x5a, sizeof(offset_pixels));
    memset(expected_offset, 0x5a, sizeof(expected_offset));
    memcpy(expected_offset + 15, magenta, 3);
    memcpy(expected_offset + 27, magenta, 3);
    glReadPixels(0, 0, 1, 2, GL_RGB, GL_UNSIGNED_BYTE, offset_pixels);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glClearColor(0, 0, 0, 0);
    if (glGetError() != GL_NO_ERROR ||
        memcmp(offset_pixels, expected_offset, sizeof(offset_pixels))) {
        fputs("RGB pixel pack offset check failed\n", stderr);
        return FALSE;
    }
    return TRUE;
}

static BOOL check_clear_during_primitive(void)
{
    const GLfloat expected[] = {1, 0, 0, 1};
    const GLubyte expected_pixel[] = {0, 0, 255, 255};
    GLubyte pixel[4] = {0};
    GLfloat actual[4] = {0};
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(1, 0, 0, 1);
    if (glGetError() != GL_NO_ERROR)
        return FALSE;

    glBegin(GL_TRIANGLES);
    glClearColor(1, 1, 1, 1);
    glEnd();
    const GLenum color_error = glGetError();

    glBegin(GL_TRIANGLES);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnd();
    const GLenum clear_error = glGetError();

    glGetFloatv(GL_COLOR_CLEAR_VALUE, actual);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (color_error != GL_INVALID_OPERATION || clear_error != GL_INVALID_OPERATION ||
        glGetError() != GL_NO_ERROR || memcmp(actual, expected, sizeof(actual)) ||
        memcmp(pixel, expected_pixel, sizeof(pixel))) {
        fputs("Clear operations during glBegin changed state or pixels, or did not report an error\n",
              stderr);
        return FALSE;
    }
    return TRUE;
}

static BOOL check_initial_zero_size(HWND wnd)
{
    const UINT flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;
    if (!SetWindowPos(wnd, NULL, 0, 0, 0, 0, flags))
        return FALSE;

    RECT client = {0};
    const BOOL empty = GetClientRect(wnd, &client) &&
                       (client.right == 0 || client.bottom == 0);
    GLenum error = GL_NO_ERROR;
    if (empty) {
        glClear(GL_COLOR_BUFFER_BIT);
        error = glGetError();
    }
    if (!SetWindowPos(wnd, NULL, 0, 0, width, height, flags))
        return FALSE;

    if (!empty || error != GL_INVALID_OPERATION) {
        fprintf(stderr, "Zero-size first clear did not report the expected error (%#x)\n", error);
        return FALSE;
    }
    // The regular clear-and-readback test verifies recovery on this context.
    return TRUE;
}

static BOOL check_resize(HWND wnd)
{
    const GLubyte red[4] = {255, 0, 0, 255};
    GLubyte pixel[4] = {};
    RECT client = {0};
    if (!GetClientRect(wnd, &client) || client.right != width || client.bottom != height)
        return FALSE;
    glViewport(0, 0, width, height);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(width - 1, height - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (glGetError() != GL_NO_ERROR || memcmp(pixel, red, sizeof(pixel)))
        return FALSE;
    resize_callback_seen = FALSE;
    resize_callback_dispatched = FALSE;
    resize_callback_armed = TRUE;
    if (!SetWindowPos(wnd, NULL, 0, 0, width * 2, height * 2,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
        return FALSE;
    resize_callback_armed = FALSE;
    if (!resize_callback_seen || !resize_callback_dispatched) {
        fputs("Resize callback dispatch failed\n", stderr);
        return FALSE;
    }
    if (!GetClientRect(wnd, &client) || client.right != width * 2 ||
        client.bottom != height * 2)
        return FALSE;
    glViewport(0, 0, client.right, client.bottom);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(width * 2 - 1, height * 2 - 1, 1, 1,
                 GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    const GLubyte green[4] = {0, 255, 0, 255};
    if (glGetError() != GL_NO_ERROR || memcmp(pixel, green, sizeof(pixel))) {
        fputs("Resized framebuffer readback failed\n", stderr);
        return FALSE;
    }
    if (!SetWindowPos(wnd, NULL, 0, 0, width, height,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
        return FALSE;
    glViewport(0, 0, width, height);
    return glGetError() == GL_NO_ERROR;
}

static BOOL check_triangle(const GLubyte color[4])
{
    const GLubyte black[4] = {0, 0, 0, 255};
    GLubyte pixels[height][width][4];
    SetLastError(ERROR_SUCCESS);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    const DWORD diagnostic = GetLastError();
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR ||
        memcmp(pixels[height / 4][width / 3], color, 4) ||
        memcmp(pixels[5 * height / 8][width / 8], color, 4) ||
        memcmp(pixels[3 * height / 4][3 * width / 4], black, sizeof(black))) {
        if (error != GL_NO_ERROR)
            fprintf(stderr, "Triangle readback failed, GL error=%#x, Win32 diagnostic=%#lx\n",
                    error, diagnostic);
        else
            fputs("Triangle readback pixels did not match\n", stderr);
        return FALSE;
    }
    return TRUE;
}

static BOOL check_matrices(BOOL double_parameters)
{
    const GLfloat identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const GLfloat shift[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.25f, 0.25f, 0, 1};
    GLdouble identity_double[16], shift_double[16];
    for (unsigned i = 0; i < 16; ++i) {
        identity_double[i] = identity[i];
        shift_double[i] = shift[i];
    }
    const GLubyte green[4] = {0, 255, 0, 255};
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glOrtho(0, 2, 0, 2, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    if (double_parameters) {
        glLoadMatrixd(identity_double);
        glScaled(2, 2, 1);
        glMultMatrixd(shift_double);
        glTranslated(0.25, 0.25, 0);
    } else {
        glLoadMatrixf(identity);
        glScalef(2, 2, 1);
        glMultMatrixf(shift);
        glTranslatef(0.25f, 0.25f, 0);
    }
    const GLfloat expected_modelview[16] = {
        2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1
    };
    const GLdouble expected_projection[16] = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, -1, -1, 0, 1
    };
    GLfloat modelview_matrix[16] = {0};
    GLdouble projection_matrix[16] = {0};
    glGetFloatv(GL_MODELVIEW_MATRIX, modelview_matrix);
    glGetDoublev(GL_PROJECTION_MATRIX, projection_matrix);
    BOOL matrices_match = TRUE;
    for (unsigned i = 0; i < 16; ++i) {
        if (modelview_matrix[i] != expected_modelview[i] ||
            projection_matrix[i] != expected_projection[i])
            matrices_match = FALSE;
    }
    if (!matrices_match)
        fputs("Matrix state query did not match the active transforms\n", stderr);
    glBegin(GL_TRIANGLES);
    glColor3ub(0, 255, 0);
    glVertex2f(-0.5f, -0.5f);
    glVertex2f(0.5f, -0.5f);
    glVertex2f(-0.5f, 0.5f);
    glEnd();
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    GLint modelview = 0, projection = 0;
    glGetIntegerv(GL_MODELVIEW_STACK_DEPTH, &modelview);
    glGetIntegerv(GL_PROJECTION_STACK_DEPTH, &projection);
    return matrices_match && modelview == 1 && projection == 1 && check_triangle(green);
}

static BOOL check_perspective(BOOL double_parameters)
{
    const GLubyte red[4] = {255, 0, 0, 255};
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glFrustum(-1, 1, -1, 1, 1, 4);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glTranslatef(0, 0, -2);
    if (double_parameters)
        glRotated(180, 0, 0, 2);
    else
        glRotatef(180, 0, 0, 2);
    glBegin(GL_TRIANGLES);
    glColor3ub(255, 0, 0);
    glVertex3f(2, 2, 0);
    glVertex3f(-2, 2, 0);
    glVertex3f(2, -2, 0);
    glEnd();
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    return check_triangle(red);
}

static BOOL check_point_or_line(GLenum primitive)
{
    GLubyte pixels[height][width][4];
    unsigned green = 0;
    BOOL center_green = FALSE;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(primitive);
    glColor3ub(0, 255, 0);
    glVertex2f(-0.5f, -0.5f);
    if (primitive != GL_POINTS)
        glVertex2f(0.5f, -0.5f);
    if (primitive == GL_LINE_STRIP || primitive == GL_LINE_LOOP)
        glVertex2f(0.5f, 0.5f);
    glEnd();
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    if (glGetError() != GL_NO_ERROR)
        return FALSE;
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            if (pixels[y][x][0] != 0 || pixels[y][x][1] != 255 || pixels[y][x][2] != 0)
                continue;
            ++green;
            if (x >= width / 2 - 2 && x <= width / 2 + 1 &&
                y >= height / 2 - 2 && y <= height / 2 + 1)
                center_green = TRUE;
        }
    // Only the line loop closes across the middle of the framebuffer.
    const BOOL passed = (primitive == GL_POINTS ? green == 1 : green >= width / 4) &&
        center_green == (primitive == GL_LINE_LOOP);
    if (!passed)
        fprintf(stderr, "Primitive %#x produced %u green pixels, center covered=%u\n",
                primitive, green, center_green);
    return passed;
}

static BOOL check_quad(GLenum primitive, BOOL generic)
{
    const GLubyte orange[] = {255, 128, 0, 255};
    const GLubyte black[] = {0, 0, 0, 255};
    GLubyte pixels[height][width][4];
    const unsigned compare_bytes = generic ? 3 : 4;

    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(primitive);
    glColor3ub(255, 128, 0);
    if (primitive == GL_QUAD_STRIP) {
        const GLfloat lower_left[] = {-0.5f, -0.5f};
        const GLdouble lower_right[] = {0.5, -0.5};
        const GLfloat middle_left[] = {-0.5f, 0, 0};
        const GLdouble middle_right[] = {0.5, 0, 0};
        const GLfloat upper_left[] = {-1, 1, 0, 2};
        const GLdouble upper_right[] = {1, 1, 0, 2};
        glVertex2fv(lower_left);
        glVertex2dv(lower_right);
        glVertex3fv(middle_left);
        glVertex3dv(middle_right);
        glVertex4fv(upper_left);
        glVertex4dv(upper_right);
    } else {
        glVertex2d(-0.5, -0.5);
        glVertex3d(0.5, -0.5, 0);
        glVertex2f(0.5f, 0.5f);
        glVertex4d(-1, 1, 0, 2);
    }
    glEnd();
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    if (glGetError() != GL_NO_ERROR)
        return FALSE;

    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            const BOOL covered = x >= width / 4 && x < 3 * width / 4 &&
                                 y >= height / 4 && y < 3 * height / 4;
            if (memcmp(pixels[y][x], covered ? orange : black, compare_bytes)) {
                fprintf(stderr, "Primitive %#x readback mismatch at (%u,%u)\n",
                        primitive, x, y);
                return FALSE;
            }
        }
    return TRUE;
}

static BOOL check_desktop(HWND wnd, const GLubyte color[4])
{
    const COLORREF expected = RGB(color[0], color[1], color[2]);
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
        if (front_inside == expected && front_outside == RGB(0, 0, 0)) {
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

static void draw_depth_triangle(GLfloat z, const GLubyte color[4])
{
    glBegin(GL_TRIANGLES);
    glColor4ub(color[0], color[1], color[2], color[3]);
    glVertex3f(-1, -1, z);
    glVertex3f(1, -1, z);
    glVertex3f(-1, 1, z);
    glEnd();
}

static BOOL check_pixel(const char *step, GLint x, GLint y, const GLubyte expected[4])
{
    GLubyte pixel[4] = {0};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    const GLenum error = glGetError();
    const BOOL matches = error == GL_NO_ERROR && memcmp(pixel, expected, sizeof(pixel)) == 0;
    printf("%s pixel=%u,%u,%u,%u error=%#x match=%d\n",
           step, pixel[0], pixel[1], pixel[2], pixel[3], error, (int)matches);
    return matches;
}

static void draw_lit_quad(GLenum mode, BOOL reverse)
{
    glBegin(mode);
    if (mode == GL_QUAD_STRIP) {
        // Put the strip on pixel centers so y = 7 samples exactly 7/15.
        glNormal3f(0, 0, -1);
        glVertex2f(-31.0f/32, -15.0f/16);
        glVertex2f(1.0f/32, -15.0f/16);
        glNormal3f(0, 0, 1);
        glVertex2f(-31.0f/32, 15.0f/16);
        glVertex2f(1.0f/32, 15.0f/16);
    } else {
        glNormal3f(0, 0, 1);
        glVertex2f(-1, -1);
        glVertex2f(reverse ? -1 : 1, reverse ? 1 : -1);
        glVertex2f(1, 1);
        glVertex2f(reverse ? 1 : -1, reverse ? -1 : 1);
    }
    glEnd();
}

static BOOL check_display_lists(void)
{
    const GLubyte black[4] = {0, 0, 0, 255}, red[4] = {255, 0, 0, 255};
    glViewport(0, 0, 16, 16);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);

    GLuint list = glGenLists(2);
    if (!list || glIsList(list) || glIsList(list + 1))
        return FALSE;
    glNewList(list, GL_COMPILE);
    glShadeModel(GL_FLAT);
    glNormal3f(1, 0, 0);
    glColor3ub(255, 0, 0);
    glBegin(GL_QUADS);
    glVertex2f(-.25f, -.25f);
    glVertex2f(.25f, -.25f);
    glVertex2f(.25f, .25f);
    glVertex2f(-.25f, .25f);
    glEnd();
    glEndList();
    glNewList(list + 1, GL_COMPILE);
    glCallList(list);
    glEndList();
    GLint shade = 0;
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    BOOL passed = glIsList(list) && glIsList(list + 1) && shade == GL_SMOOTH &&
        check_pixel("Compile-only list", 8, 8, black);
    glTranslatef(.5f, 0, 0);
    glCallList(list + 1);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    passed = passed && shade == GL_FLAT &&
        check_pixel("List replay uses current modelview", 12, 8, red) &&
        check_pixel("List did not draw at compile coordinates", 8, 8, black);
    glDeleteLists(list, 2);
    glCallList(list + 1);
    passed = passed && !glIsList(list) && !glIsList(list + 1);
    glLoadIdentity();
    glNormal3f(0, 0, 1);
    glShadeModel(GL_SMOOTH);
    return passed && glGetError() == GL_NO_ERROR;
}

static BOOL check_shared_lists(HDC dc, HGLRC *source)
{
    const GLubyte red[4] = {255, 0, 0, 255};
    const GLubyte green[4] = {0, 255, 0, 255};
    BOOL passed = FALSE;
    DWORD error;
    HGLRC dest = NULL;
    const char *stage = "define source list";
    const GLuint list = glGenLists(1);
    if (!list)
        goto done;
    glNewList(list, GL_COMPILE);
    glShadeModel(GL_FLAT);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEndList();
    if (!glIsList(list) || glGetError() != GL_NO_ERROR)
        goto done;

    stage = "create and bind destination";
    dest = wglCreateContext(dc);
    if (!dest || !wglMakeCurrent(dc, dest))
        goto done;

    stage = "reject populated destination and preserve both definitions";
    if (glIsList(list))
        goto done;
    glNewList(list, GL_COMPILE);
    glShadeModel(GL_SMOOTH);
    glEndList();
    SetLastError(ERROR_SUCCESS);
    const BOOL rejected_share = !wglShareLists(*source, dest);
    const DWORD share_error = GetLastError();
    printf("Populated destination share rejected=%d Win32Error=%lu\n",
           rejected_share, share_error);
    if (!rejected_share)
        goto done;
    GLint shade = 0;
    glShadeModel(GL_FLAT);
    glCallList(list);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    if (!glIsList(list) || shade != GL_SMOOTH || glGetError() != GL_NO_ERROR)
        goto done;
    glDeleteLists(list, 1);
    if (!wglMakeCurrent(dc, *source))
        goto done;
    glShadeModel(GL_SMOOTH);
    glCallList(list);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    if (!glIsList(list) || shade != GL_FLAT || glGetError() != GL_NO_ERROR)
        goto done;

    stage = "share and replay source list in rebound destination";
    if (!wglShareLists(*source, dest) || !wglMakeCurrent(dc, dest))
        goto done;
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    if (shade != GL_SMOOTH || !glIsList(list))
        goto done;
    glCallList(list);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    if (shade != GL_FLAT || glGetError() != GL_NO_ERROR)
        goto done;

    stage = "publish destination list back to source";
    const GLuint other = glGenLists(1);
    if (!other || other == list)
        goto done;
    glNewList(other, GL_COMPILE);
    glShadeModel(GL_SMOOTH);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEndList();
    if (!wglMakeCurrent(dc, *source) || !glIsList(other))
        goto done;
    glCallList(other);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    if (shade != GL_SMOOTH || glGetError() != GL_NO_ERROR)
        goto done;

    stage = "delete creator first and replay in surviving context";
    if (!wglMakeCurrent(NULL, NULL) || !wglDeleteContext(*source))
        goto done;
    *source = NULL;
    if (!wglMakeCurrent(dc, dest) || !glIsList(list) || !glIsList(other))
        goto done;
    glCallList(other);
    glCallList(list);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    if (shade != GL_FLAT || glGetError() != GL_NO_ERROR ||
        !check_pixel("Shared source list after creator deletion", 8, 8, red))
        goto done;
    glCallList(other);
    if (!check_pixel("Shared destination list after creator deletion", 8, 8, green))
        goto done;
    glDeleteLists(list, 1);
    if (glIsList(list) || !glIsList(other) || glGetError() != GL_NO_ERROR)
        goto done;
    stage = "release and delete last context";
    passed = TRUE;

done:
    error = GetLastError();
    if (!wglMakeCurrent(NULL, NULL) && passed) {
        error = GetLastError();
        passed = FALSE;
    }
    if (dest && !wglDeleteContext(dest) && passed) {
        error = GetLastError();
        passed = FALSE;
    }
    if (!passed)
        return win32_failure(stage, error);
    puts("Shared display-list lifetime passed");
    return TRUE;
}

static BOOL check_lighting(void)
{
    const GLfloat direction[4] = {1, 0, 0, 0};
    const GLfloat red_material[4] = {1, 0, 0, 1}, no_ambient[4] = {0, 0, 0, 1};
    const GLubyte red[4] = {255, 0, 0, 255}, scaled_red[4] = {51, 0, 0, 255},
                  black[4] = {0, 0, 0, 255}, green[4] = {0, 255, 0, 255};
    GLint shade = 0, lights = 0, cull = 0, winding = 0;
    GLfloat normal[3];
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    glGetIntegerv(GL_MAX_LIGHTS, &lights);
    glGetIntegerv(GL_CULL_FACE_MODE, &cull);
    glGetIntegerv(GL_FRONT_FACE, &winding);
    glGetFloatv(GL_CURRENT_NORMAL, normal);
    if (shade != GL_SMOOTH || lights != 8 || cull != GL_BACK || winding != GL_CCW ||
        normal[0] != 0 || normal[1] != 0 || normal[2] != 1 ||
        glIsEnabled(GL_LIGHTING) || glIsEnabled(GL_LIGHT0) ||
        glIsEnabled(GL_NORMALIZE) || glIsEnabled(GL_CULL_FACE) || glGetError())
        return FALSE;

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(3, 2, -5);
    glRotatef(-90, 0, 1, 0);
    // Light position uses modelview at the call, even with projection selected.
    glMatrixMode(GL_PROJECTION);
    glLightfv(GL_LIGHT0, GL_POSITION, direction);
    GLfloat eye_position[4];
    glGetLightfv(GL_LIGHT0, GL_POSITION, eye_position);
    if (fabsf(eye_position[0]) > 1.e-6f || eye_position[1] != 0 ||
        eye_position[2] != 1 || eye_position[3] != 0)
        return FALSE;
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glScalef(1, 1, 5);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, red_material);
    glMaterialfv(GL_FRONT, GL_AMBIENT, no_ambient);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glShadeModel(GL_FLAT);
    draw_lit_quad(GL_QUAD_STRIP, FALSE);
    if (!check_pixel("Lighting flat strip first triangle", 12, 2, scaled_red) ||
        !check_pixel("Lighting flat strip second triangle", 3, 13, scaled_red))
        return FALSE;

    glEnable(GL_NORMALIZE);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    GLboolean normalize = GL_FALSE;
    glGetBooleanv(GL_NORMALIZE, &normalize);
    if (shade != GL_FLAT || !normalize || !glIsEnabled(GL_LIGHTING) || !glIsEnabled(GL_LIGHT0))
        return FALSE;
    draw_lit_quad(GL_QUAD_STRIP, FALSE);
    if (!check_pixel("Lighting normalized strip", 12, 2, red))
        return FALSE;
    glShadeModel(GL_SMOOTH);
    draw_lit_quad(GL_QUAD_STRIP, FALSE);
    if (!check_pixel("Lighting smooth strip 7/15", 8, 7, (GLubyte[4]){119, 0, 0, 255}))
        return FALSE;

    // The four corners see a cosine of 4/5 before the 1/2 attenuation.
    const GLfloat point[4] = {0, 0, 1.88561808f, 1};
    const GLfloat back_material[4] = {0, 1, 0, .5f};
    GLfloat stored[4];
    glMaterialfv(GL_BACK, GL_DIFFUSE, back_material);
    glGetMaterialfv(GL_BACK, GL_DIFFUSE, stored);
    if (memcmp(stored, back_material, sizeof(stored)))
        return FALSE;
    glLoadIdentity();
    glLightfv(GL_LIGHT0, GL_POSITION, point);
    glLightf(GL_LIGHT0, GL_CONSTANT_ATTENUATION, 2);
    draw_lit_quad(GL_QUADS, TRUE);
    if (!check_pixel("Lighting positional attenuation and one-sided back",
                     8, 8, (GLubyte[4]){102, 0, 0, 255}))
        return FALSE;

    glDisable(GL_LIGHT0);
    draw_lit_quad(GL_QUADS, FALSE);
    if (!check_pixel("Lighting disabled light", 8, 8, black))
        return FALSE;
    glDisable(GL_LIGHTING);
    glEnable(GL_CULL_FACE);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3ub(0, 255, 0);
    draw_lit_quad(GL_QUADS, TRUE);
    if (!check_pixel("Cull clockwise back", 8, 8, black))
        return FALSE;
    draw_lit_quad(GL_QUADS, FALSE);
    if (!check_pixel("Cull preserves counterclockwise front", 8, 8, green))
        return FALSE;
    glFrontFace(GL_CW);
    glClear(GL_COLOR_BUFFER_BIT);
    draw_lit_quad(GL_QUADS, FALSE);
    if (!check_pixel("FrontFace CW reverses culling", 8, 8, black))
        return FALSE;
    glCullFace(GL_FRONT);
    draw_lit_quad(GL_QUADS, FALSE);
    if (!check_pixel("Cull front preserves back", 8, 8, green))
        return FALSE;

    glBegin(GL_TRIANGLES);
    glMaterialfv(GL_FRONT, GL_DIFFUSE, red_material);
    glNormal3f(0, 0, 1);
    glEnd();
    if (glGetError() != GL_NO_ERROR)
        return FALSE;
    glBegin(GL_TRIANGLES);
    glLightfv(GL_LIGHT0, GL_POSITION, direction);
    glEnd();
    if (glGetError() != GL_INVALID_OPERATION)
        return FALSE;
    glShadeModel(GL_LIGHTING);
    if (glGetError() != GL_INVALID_ENUM)
        return FALSE;
    glEnable(GL_POSITION);
    if (glGetError() != GL_INVALID_ENUM)
        return FALSE;
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glDisable(GL_CULL_FACE);
    glDisable(GL_NORMALIZE);
    glLoadIdentity();
    printf("Lighting state and exact pixels passed\n");
    return glGetError() == GL_NO_ERROR;
}

static BOOL check_depth(HWND wnd)
{
    const GLubyte green[4] = {0, 255, 0, 255}, red[4] = {255, 0, 0, 255},
                  black[4] = {0, 0, 0, 255};
    const GLint x = width / 4, y = height / 4;
    const UINT flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;
    GLint func = 0;
    GLdouble clear_value = 0;
    GLboolean write = GL_FALSE;
    glGetIntegerv(GL_DEPTH_FUNC, &func);
    glGetDoublev(GL_DEPTH_CLEAR_VALUE, &clear_value);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &write);
    if (glIsEnabled(GL_DEPTH_TEST) || func != GL_LESS || clear_value != 1.0 || !write ||
        glGetError() != GL_NO_ERROR) {
        fputs("Unexpected default depth state\n", stderr);
        return FALSE;
    }

    glEnable(GL_DEPTH_TEST);
    if (!glIsEnabled(GL_DEPTH_TEST))
        return FALSE;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw_depth_triangle(-0.5f, green);
    draw_depth_triangle(0.5f, red);
    draw_depth_triangle(-0.5f, red);
    if (!check_pixel("Depth LESS near, far and equal", x, y, green))
        return FALSE;

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw_depth_triangle(0.5f, red);
    draw_depth_triangle(-0.5f, green);
    if (!check_pixel("Depth LESS far then near", x, y, green))
        return FALSE;
    glClear(GL_COLOR_BUFFER_BIT);
    draw_depth_triangle(0.5f, red);
    if (!check_pixel("Depth color-only clear keeps depth", x, y, black))
        return FALSE;
    glClear(GL_DEPTH_BUFFER_BIT);
    draw_depth_triangle(0.5f, red);
    if (!check_pixel("Depth depth-only clear admits far", x, y, red))
        return FALSE;

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDepthMask(GL_FALSE);
    draw_depth_triangle(-0.5f, green);
    glDepthMask(GL_TRUE);
    draw_depth_triangle(0.5f, red);
    if (!check_pixel("Depth masked draw preserves depth", x, y, red))
        return FALSE;
    glDepthMask(GL_FALSE);
    glClearDepth(2.0);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT);
    draw_depth_triangle(0.75f, red);
    if (!check_pixel("Depth masked clear preserves depth", x, y, black))
        return FALSE;

    glClearDepth(-1.0);
    glClear(GL_DEPTH_BUFFER_BIT);
    draw_depth_triangle(-0.5f, green);
    if (!check_pixel("Depth LESS rejects against clamped zero", x, y, black))
        return FALSE;
    glDepthFunc(GL_GREATER);
    draw_depth_triangle(-0.5f, green);
    draw_depth_triangle(0.5f, red);
    draw_depth_triangle(-0.5f, green);
    if (!check_pixel("Depth GREATER selects far", x, y, red))
        return FALSE;

    glDepthFunc(GL_LESS);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);
    if (glIsEnabled(GL_DEPTH_TEST))
        return FALSE;
    draw_depth_triangle(-0.5f, green);
    draw_depth_triangle(0.5f, red);
    if (!check_pixel("Depth disabled draws far last", x, y, red))
        return FALSE;
    glEnable(GL_DEPTH_TEST);
    draw_depth_triangle(0.75f, green);
    if (!check_pixel("Depth disabled draws leave depth clear", x, y, green))
        return FALSE;

    if (!SetWindowPos(wnd, NULL, 0, 0, width * 2, height * 2, flags))
        return FALSE;
    glViewport(0, 0, width * 2, height * 2);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw_depth_triangle(-0.5f, green);
    draw_depth_triangle(0.5f, red);
    if (!check_pixel("Depth resized beyond old attachment", width + 2, y, green))
        return FALSE;

    if (!SetWindowPos(wnd, NULL, 0, 0, 0, 0, flags))
        return FALSE;
    glClear(GL_DEPTH_BUFFER_BIT);
    const GLenum zero_error = glGetError();
    if (!SetWindowPos(wnd, NULL, 0, 0, width * 2, height * 2, flags) ||
        zero_error != GL_INVALID_OPERATION)
        return FALSE;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw_depth_triangle(0.5f, red);
    draw_depth_triangle(-0.5f, green);
    draw_depth_triangle(0.5f, red);
    if (!check_pixel("Depth restored same size after zero", width + 2, y, green) ||
        !SetWindowPos(wnd, NULL, 0, 0, width, height, flags))
        return FALSE;
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    return glGetError() == GL_NO_ERROR;
}

static BOOL check_swap(HDC dc, const char *stage, unsigned frame)
{
    const DWORD diagnostic = GetLastError();
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        fprintf(stderr, "%s frame %u failed before SwapBuffers, GL error=%#x, Win32 diagnostic=%#lx\n",
                stage, frame, error, diagnostic);
        return FALSE;
    }

    SetLastError(ERROR_SUCCESS);
    if (!SwapBuffers(dc)) {
        const DWORD swap_error = GetLastError();
        fprintf(stderr, "%s frame %u SwapBuffers failed, Win32 error=%lu (%#lx)\n",
                stage, frame, swap_error, swap_error);
        return FALSE;
    }
    return TRUE;
}

static BOOL check_solid_swap_pixels(HWND wnd, HDC dc)
{
    static const GLubyte colors[][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}};
    static const POINT samples[] = {{8, 4}, {16, 8}, {24, 12}};
    GLubyte pixels[height][width][4];
    HDC screen = GetDC(NULL);
    if (!screen)
        return win32_failure("GetDC(desktop)", GetLastError());
    BOOL passed = FALSE;
    for (unsigned frame = 0; frame < ARRAYSIZE(colors); ++frame) {
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                goto done;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        glViewport(0, 0, width, height);
        glClearColor(colors[frame][0] / 255.0f, colors[frame][1] / 255.0f,
                     colors[frame][2] / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (glGetError() != GL_NO_ERROR) {
            fprintf(stderr, "Solid frame %u GPU readback error\n", frame);
            goto done;
        }
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                if (memcmp(pixels[y][x], colors[frame], 4)) {
                    fprintf(stderr, "Solid frame %u GPU mismatch at %u,%u\n", frame, x, y);
                    goto done;
                }
        if (!check_swap(dc, "Solid", frame))
            goto done;
        BOOL visible = FALSE;
        for (unsigned attempt = 0; attempt < 40 && !visible; ++attempt) {
            visible = TRUE;
            for (unsigned i = 0; i < ARRAYSIZE(samples); ++i) {
                POINT point = samples[i];
                if (!ClientToScreen(wnd, &point) || WindowFromPoint(point) != wnd) {
                    fprintf(stderr, "Solid frame %u sample %u occluded or outside owned client\n", frame, i);
                    goto done;
                }
                const COLORREF pixel = GetPixel(screen, point.x, point.y);
                if (pixel != RGB(colors[frame][0], colors[frame][1], colors[frame][2]))
                    visible = FALSE;
            }
            if (!visible)
                Sleep(25);
        }
        if (!visible) {
            fprintf(stderr, "Solid frame %u desktop pixels did not match\n", frame);
            goto done;
        }
        printf("SolidFrame=%u GPUExact=%u SwapBuffers=1 OwnedDesktopPixels=%u\n",
               frame, width * height, (unsigned)ARRAYSIZE(samples));
    }
    passed = TRUE;
done:
    ReleaseDC(NULL, screen);
    return passed;
}

static BOOL check_depth_present(HWND wnd, HDC dc)
{
    const GLubyte green[4] = {0, 255, 0, 255}, red[4] = {255, 0, 0, 255};
    SetLastError(ERROR_SUCCESS);
    glEnable(GL_DEPTH_TEST);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw_depth_triangle(-0.5f, green);
    draw_depth_triangle(0.5f, red);
    if (!check_swap(dc, "Depth enabled", 0))
        return FALSE;
    puts("Depth enabled SwapBuffers passed");
    if (!check_desktop(wnd, green))
        return FALSE;

    SetLastError(ERROR_SUCCESS);
    glDisable(GL_DEPTH_TEST);
    glClear(GL_COLOR_BUFFER_BIT);
    draw_depth_triangle(-0.5f, green);
    draw_depth_triangle(0.5f, red);
    if (!check_swap(dc, "Depth disabled", 0))
        return FALSE;
    puts("Depth disabled SwapBuffers passed");
    return check_desktop(wnd, red);
}

static BOOL check_draw_and_swap(HWND wnd, HDC dc, unsigned frames)
{
    const GLubyte sample_colors[][4] = {{0, 255, 0, 255}, {255, 0, 0, 255}};
    const GLubyte intermediate_color[4] = {0, 0, 255, 255};
    const GLenum primitives[] = {GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN};
    const unsigned sample_interval = 16;
    const ULONGLONG start = GetTickCount64();
    unsigned samples = 0;

    for (unsigned frame = 0; frame < frames; ++frame) {
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                return FALSE;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        const BOOL sample = frame == 0 || (frame + 1) % sample_interval == 0 ||
                            frame + 1 == frames;
        const GLubyte *color = sample ? sample_colors[samples % ARRAYSIZE(sample_colors)]
                                      : intermediate_color;
        SetLastError(ERROR_SUCCESS);
        draw_frame(color, primitives[samples % ARRAYSIZE(primitives)]);
        if (sample && !check_triangle(color))
            return FALSE;
        if (!check_swap(dc, "Triangle", frame))
            return FALSE;
        if (sample) {
            printf("Frame=%u Triangle readback and SwapBuffers passed\n", frame);
            if (!check_desktop(wnd, color))
                return FALSE;
            ++samples;
        }
    }

    printf("PresentedFrames=%u VerifiedFrames=%u ElapsedMs=%llu\n",
           frames, samples, GetTickCount64() - start);
    return TRUE;
}

static BOOL check_icd(const char *renderer)
{
    // The OSVGPU ICD returns GL_RENDERER directly from static DLL storage.
    HMODULE icd;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)renderer, &icd)) {
        fputs("Current GL_RENDERER address does not identify an ICD image\n", stderr);
        return FALSE;
    }
    WCHAR path[32768], expected[32768];
    const DWORD length = GetModuleFileNameW(icd, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path))
        return win32_failure("GetModuleFileNameW(ICD)", GetLastError());
    const WCHAR *name = wcsrchr(path, L'\\');
    if (!name || _wcsicmp(name + 1, L"osvgpu-gl-icd.dll") != 0) {
        fprintf(stderr, "Unexpected current GL_RENDERER image: %ls\n", path);
        return FALSE;
    }
    printf("ICD=%ls\n", path);

    SetLastError(ERROR_SUCCESS);
    const DWORD expected_length = GetEnvironmentVariableW(L"OSVGPU_EXPECT_ICD", expected,
                                                           ARRAYSIZE(expected));
    if (!expected_length && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        return TRUE;
    if (!expected_length || expected_length >= ARRAYSIZE(expected) ||
        !((expected[0] && expected[1] == L':' && expected[2] == L'\\') ||
          (expected[0] == L'\\' && expected[1] == L'\\'))) {
        fputs("OSVGPU_EXPECT_ICD must name an absolute Windows DLL path\n", stderr);
        return FALSE;
    }
    if (CompareStringOrdinal(expected, -1, path, -1, TRUE) != CSTR_EQUAL) {
        fprintf(stderr, "Loaded ICD path mismatch, expected=%ls actual=%ls\n", expected, path);
        return FALSE;
    }
    return TRUE;
}

int main(int argc, char **argv)
{
    const BOOL generic = argc == 2 && strcmp(argv[1], "--generic") == 0;
    const BOOL share_lists = argc == 2 && strcmp(argv[1], "--share-lists") == 0;
    const BOOL solid_swap_pixels = argc == 2 && strcmp(argv[1], "--solid-swap-pixels") == 0;
    const BOOL normal_state = argc == 2 && strcmp(argv[1], "--normal-state") == 0;
    const BOOL depth = argc > 1 && strcmp(argv[1], "--choose-depth") == 0;
    const BOOL gdi = depth || (argc > 1 && strcmp(argv[1], "--choose") == 0);
    const int first = gdi ? 2 : 1;
    unsigned frames = 1;
    if (argc == first + 2 && strcmp(argv[first], "--frames") == 0) {
        char *end;
        const unsigned long count = strtoul(argv[first + 1], &end, 10);
        if (*end || !count || count > 10000)
            return 2;
        frames = (unsigned)count;
    } else if (argc != first && !generic && !share_lists && !solid_swap_pixels && !normal_state) {
        fprintf(stderr, "Usage: %s [--generic | --share-lists | --solid-swap-pixels | --normal-state | [--choose | --choose-depth] [--frames count]]\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    const HINSTANCE instance = GetModuleHandleW(NULL);
    const WNDCLASSW wc = {.style = CS_OWNDC, .lpfnWndProc = fixture_wndproc,
                          .hInstance = instance, .lpszClassName = L"OSVGPU WGL fixture"};
    if (!RegisterClassW(&wc)) {
        win32_failure("RegisterClassW", GetLastError());
        return 1;
    }
    POINT origin = {0, 0};
    if (!generic && !osvgpu_display_origin(&origin))
        return 1;
    HWND wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName,
                               L"OSVGPU WGL fixture", WS_POPUP,
                             origin.x, origin.y, width, height, NULL, NULL, instance, NULL);
    if (!wnd) {
        win32_failure("CreateWindowExW", GetLastError());
        return 1;
    }
    ShowWindow(wnd, SW_SHOWNOACTIVATE);
    UpdateWindow(wnd);
    const HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd = {0};
    HGLRC rc = NULL;
    int result = 1;
    if (!dc) {
        win32_failure("GetDC", GetLastError());
        goto done;
    }
    const int format = gdi ? choose_gdi_format(dc, &pfd, depth) : choose_format(dc, generic, &pfd);
    if (!format)
        goto done;
    SetLastError(ERROR_SUCCESS);
    if (!SetPixelFormat(dc, format, &pfd)) {
        win32_failure("SetPixelFormat", GetLastError());
        goto done;
    }
    printf("PixelFormat=%d Flags=%#lx AlphaBits=%u DepthBits=%u PID=%lu\n",
           format, pfd.dwFlags, pfd.cAlphaBits, pfd.cDepthBits, GetCurrentProcessId());
    SetLastError(ERROR_SUCCESS);
    rc = wglCreateContext(dc);
    if (!rc) {
        win32_failure("wglCreateContext", GetLastError());
        goto done;
    }
    SetLastError(ERROR_SUCCESS);
    if (!wglMakeCurrent(dc, rc)) {
        win32_failure("wglMakeCurrent", GetLastError());
        goto done;
    }
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    if (!vendor || !renderer || !version) {
        fprintf(stderr, "glGetString failed, GL error=%#x\n", glGetError());
        goto done;
    }
    printf("Vendor=%s\nRenderer=%s\nVersion=%s\n", vendor, renderer, version);

    const DWORD generic_flags = pfd.dwFlags & (PFD_GENERIC_FORMAT | PFD_GENERIC_ACCELERATED);
    const BOOL software = strcmp(renderer, "GDI Generic") == 0 ||
                          generic_flags == PFD_GENERIC_FORMAT;
    if (!generic && software) {
        fputs("GDI software fallback selected\n", stderr);
        goto done;
    }
    const char *expected_renderer = generic ? "GDI Generic" : "OSVGPU hardware ICD (D3D11 triangle)";
    if (strcmp(renderer, expected_renderer) != 0 || (!generic && generic_flags)) {
        fprintf(stderr, "Unexpected GL implementation, expected renderer=%s, pixel format flags=%#lx\n",
                expected_renderer, pfd.dwFlags);
        goto done;
    }
    if (!generic && !check_icd(renderer))
        goto done;
    if (share_lists) {
        result = check_shared_lists(dc, &rc) ? 0 : 1;
        goto done;
    }
    if (normal_state) {
        result = check_normal_dispatch() ? 0 : 1;
        goto done;
    }
    if (solid_swap_pixels) {
        result = check_solid_swap_pixels(wnd, dc) ? 0 : 1;
        goto done;
    }
    const DWORD required = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    if (gdi && ((pfd.dwFlags & required) != required || pfd.iPixelType != PFD_TYPE_RGBA ||
                pfd.cDepthBits != (depth ? 16 : 0))) {
        fprintf(stderr, "GDI pixel format did not meet the RGBA double-buffer/depth request\n");
        goto done;
    }
    if ((generic || check_initial_zero_size(wnd)) &&
        check_pixels(generic) && check_pixel_pack() &&
        (generic || (check_initial_state(depth) && check_color_state() && check_clear_during_primitive() &&
                     check_viewport() && check_resize(wnd) &&
                     check_matrices(FALSE) && check_matrices(TRUE) &&
                     check_perspective(FALSE) && check_perspective(TRUE))) &&
        check_quad(GL_QUADS, generic) && check_quad(GL_QUAD_STRIP, generic) &&
        check_quad(GL_POLYGON, generic) &&
        check_point_or_line(GL_POINTS) && check_point_or_line(GL_LINES) &&
        check_point_or_line(GL_LINE_STRIP) && check_point_or_line(GL_LINE_LOOP) &&
        (generic || (check_lighting() && check_display_lists())) &&
        (!depth || (check_depth(wnd) && check_depth_present(wnd, dc))) &&
        (generic || (check_draw_and_swap(wnd, dc, frames) && check_shared_lists(dc, &rc))))
        result = 0;
done:
    if (result)
        fputs("WGL test failed\n", stderr);
    if (rc) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(rc);
    }
    if (dc)
        ReleaseDC(wnd, dc);
    DestroyWindow(wnd);
    return result;
}
