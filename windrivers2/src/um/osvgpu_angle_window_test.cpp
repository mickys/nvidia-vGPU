// SPDX-License-Identifier: MIT
#include <windows.h>
#include <dwmapi.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_angle.h>
#include <GLES3/gl3.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

constexpr char display_name[] = "\\\\.\\DISPLAY2";

static BOOL CALLBACK find_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM data)
{
    auto &rect = *reinterpret_cast<RECT *>(data);
    MONITORINFOEXA info = {};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoA(monitor, &info) && strcmp(info.szDevice, display_name) == 0) {
        rect = info.rcMonitor;
        return FALSE;
    }
    return TRUE;
}

static void pump_messages()
{
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if ((argc != 2 && argc != 4) ||
        (strcmp(argv[1], "nvidia") && strcmp(argv[1], "warp")) ||
        (argc == 4 && ((strcmp(argv[2], "hwnd") && strcmp(argv[2], "dcomp")) ||
                      (strcmp(argv[3], "readback-first") && strcmp(argv[3], "swap-first"))))) {
        fprintf(stderr, "usage: %s nvidia|warp [hwnd|dcomp readback-first|swap-first]\n", argv[0]);
        return 1;
    }
    const bool warp = strcmp(argv[1], "warp") == 0;
    const bool direct_composition = argc == 4 && strcmp(argv[2], "dcomp") == 0;
    const bool readback_first = argc == 4 && strcmp(argv[3], "readback-first") == 0;
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    printf("mode=%s pid=%lu session=%lu\n", argv[1], GetCurrentProcessId(), session);
    if (session == 0 || session != WTSGetActiveConsoleSessionId())
        return 1;
    if (!SetProcessDPIAware())
        return 1;
    constexpr int size = 192;
    RECT monitor = {};
    EnumDisplayMonitors(nullptr, nullptr, find_monitor, reinterpret_cast<LPARAM>(&monitor));
    if (monitor.right - monitor.left < size || monitor.bottom - monitor.top < size) {
        puts("DISPLAY2 missing or too small");
        return 1;
    }
    printf("display=%s rect=%ld,%ld-%ld,%ld\n", display_name, monitor.left, monitor.top,
           monitor.right, monitor.bottom);
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls = {};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = instance;
    cls.lpszClassName = L"OsvgpuAngleWindowTest";
    if (!RegisterClassW(&cls))
        return 1;
    const int left = (monitor.left + monitor.right - size) / 2;
    const int top = (monitor.top + monitor.bottom - size) / 2;
    HWND window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"ANGLE D3D11 probe",
                                  WS_POPUP, left, top, size, size, nullptr, nullptr, instance, nullptr);
    if (!window)
        return 1;
    if (!SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                      SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW))
        return 1;
    pump_messages();

    // Search the executable's private directory and System32 for dependencies.
    constexpr DWORD dll_search = LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
    if (!SetDefaultDllDirectories(dll_search))
        return 1;
    HMODULE egl = LoadLibraryExW(L"libEGL.dll", nullptr, dll_search);
    if (!egl) {
        printf("libEGL.dll load error=%lu\n", GetLastError());
        return 1;
    }
    HMODULE gles = LoadLibraryExW(L"libGLESv2.dll", nullptr, dll_search);
    if (!gles) {
        printf("libGLESv2.dll load error=%lu\n", GetLastError());
        return 1;
    }
#define LOAD(module, name) auto p##name = reinterpret_cast<decltype(&name)>(GetProcAddress(module, #name)); if (!p##name) return 2
    LOAD(egl, eglGetProcAddress);
    LOAD(egl, eglGetError);
    LOAD(egl, eglQueryString);
    LOAD(egl, eglInitialize);
    LOAD(egl, eglBindAPI);
    LOAD(egl, eglChooseConfig);
    LOAD(egl, eglCreateWindowSurface);
    LOAD(egl, eglQuerySurface);
    LOAD(egl, eglSwapInterval);
    LOAD(egl, eglSwapBuffers);
    LOAD(egl, eglDestroySurface);
    LOAD(egl, eglDestroyContext);
    LOAD(egl, eglTerminate);
    LOAD(egl, eglCreateContext);
    LOAD(egl, eglMakeCurrent);
    LOAD(gles, glGetString);
    LOAD(gles, glClearColor);
    LOAD(gles, glClear);
    LOAD(gles, glReadPixels);
    LOAD(gles, glGetError);
    LOAD(gles, glCreateShader);
    LOAD(gles, glShaderSource);
    LOAD(gles, glCompileShader);
    LOAD(gles, glGetShaderiv);
    LOAD(gles, glGetShaderInfoLog);
    LOAD(gles, glCreateProgram);
    LOAD(gles, glUseProgram);
    LOAD(gles, glAttachShader);
    LOAD(gles, glLinkProgram);
    LOAD(gles, glGetProgramiv);
    LOAD(gles, glGetProgramInfoLog);
    LOAD(gles, glGenBuffers);
    LOAD(gles, glBindBuffer);
    LOAD(gles, glBufferData);
    LOAD(gles, glVertexAttribPointer);
    LOAD(gles, glEnableVertexAttribArray);
    LOAD(gles, glGenTextures);
    LOAD(gles, glBindTexture);
    LOAD(gles, glTexParameteri);
    LOAD(gles, glTexImage2D);
    LOAD(gles, glGetUniformLocation);
    LOAD(gles, glUniform1i);
    LOAD(gles, glDisable);
    LOAD(gles, glDrawElements);
    LOAD(gles, glViewport);
#undef LOAD
    auto getPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(peglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (!getPlatformDisplay) return 2;
    const EGLint attrs[] = {
        EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
        EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE, warp ? EGL_PLATFORM_ANGLE_DEVICE_TYPE_D3D_WARP_ANGLE : EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE,
        EGL_NONE,
    };
    const EGLint wanted[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
        EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    const EGLint contextAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLDisplay display = getPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, EGL_DEFAULT_DISPLAY, attrs);
    EGLint major = 0, minor = 0, count = 0;
    EGLConfig config = nullptr;
#define REQUIRE(call) if (!(call)) {printf("%s failed EGL error=0x%x\n", #call, peglGetError()); return 3;}
    REQUIRE(display != EGL_NO_DISPLAY)
    REQUIRE(peglInitialize(display, &major, &minor))
    printf("EGL %d.%d vendor=%s\n", major, minor, peglQueryString(display, EGL_VENDOR));
    const char *extensions = peglQueryString(display, EGL_EXTENSIONS);
    REQUIRE(extensions)
    constexpr char extension_name[] = "EGL_ANGLE_direct_composition";
    const char *extension = strstr(extensions, extension_name);
    const bool composition_supported = extension &&
        (extension == extensions || extension[-1] == ' ') &&
        (extension[sizeof(extension_name) - 1] == ' ' ||
         extension[sizeof(extension_name) - 1] == '\0');
    printf("surface=%s EGL_ANGLE_direct_composition=%s readback_order=%s\n",
           direct_composition ? "dcomp" : "hwnd", composition_supported ? "advertised" : "absent",
           argc == 2 ? "legacy" : readback_first ? "readback-first" : "swap-first");
    if (direct_composition && !composition_supported) {
        peglTerminate(display);
        DestroyWindow(window);
        return 10;
    }
    REQUIRE(peglBindAPI(EGL_OPENGL_ES_API))
    REQUIRE(peglChooseConfig(display, wanted, &config, 1, &count) && count)
    const EGLint surface_attrs[] = {
        EGL_DIRECT_COMPOSITION_ANGLE, direct_composition ? EGL_TRUE : EGL_FALSE, EGL_NONE,
    };
    EGLSurface surface = peglCreateWindowSurface(display, config, window,
                                                 composition_supported ? surface_attrs : nullptr);
    REQUIRE(surface != EGL_NO_SURFACE)
    puts("eglCreateWindowSurface=EGL_SUCCESS");
    if (composition_supported) {
        EGLint composition = EGL_FALSE;
        REQUIRE(peglQuerySurface(display, surface, EGL_DIRECT_COMPOSITION_ANGLE, &composition))
        printf("eglQuerySurface EGL_DIRECT_COMPOSITION_ANGLE=%d\n", composition);
        if (composition != surface_attrs[1])
            return 3;
    }
    EGLContext context = peglCreateContext(display, config, EGL_NO_CONTEXT, contextAttrs);
    REQUIRE(context != EGL_NO_CONTEXT)
    REQUIRE(peglMakeCurrent(display, surface, surface, context))
    EGLint width = 0, height = 0;
    REQUIRE(peglQuerySurface(display, surface, EGL_WIDTH, &width))
    REQUIRE(peglQuerySurface(display, surface, EGL_HEIGHT, &height))
    REQUIRE(peglSwapInterval(display, 1))
    printf("window=%d,%d size=%dx%d swapInterval=1\n", left, top, width, height);
    if (width != size || height != size)
        return 3;

    const char *renderer = reinterpret_cast<const char *>(pglGetString(GL_RENDERER));
    printf("GL renderer=%s version=%s\n", renderer, pglGetString(GL_VERSION));
    if (!renderer || !strstr(renderer, "Direct3D11") ||
        !strstr(renderer, warp ? "0x0000008C" : "0x000026B1"))
        return 3;
    if (HMODULE umd = GetModuleHandleW(L"osvgpu-wddm-umd.dll")) {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(umd, path, MAX_PATH);
        printf("process UMD=%ls\n", path);
    }
    const char *vs = "#version 300 es\nlayout(location=0) in vec2 position; out vec2 uv; void main(){uv=position+0.5;gl_Position=vec4(position,0.0,1.0);}";
    const char *fs = "#version 300 es\nprecision highp float; in vec2 uv; uniform sampler2D tex; out vec4 color; void main(){color=texture(tex,uv);}";
    auto shader = [&](GLenum type, const char *source) {
        GLuint object = pglCreateShader(type);
        pglShaderSource(object, 1, &source, nullptr);
        pglCompileShader(object);
        GLint ok = 0;
        pglGetShaderiv(object, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[4096] = {};
            pglGetShaderInfoLog(object, sizeof(log), nullptr, log);
            printf("compile error=%s\n", log);
            exit(5);
        }
        return object;
    };
    GLuint program = pglCreateProgram();
    pglAttachShader(program, shader(GL_VERTEX_SHADER, vs));
    pglAttachShader(program, shader(GL_FRAGMENT_SHADER, fs));
    pglLinkProgram(program);
    GLint linked = 0;
    pglGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096] = {};
        pglGetProgramInfoLog(program, sizeof(log), nullptr, log);
        printf("link error=%s\n", log);
        return 6;
    }
    pglUseProgram(program);
    const GLfloat positions[] = {-0.5f,-0.5f, 0.5f,-0.5f, 0.5f,0.5f, -0.5f,0.5f};
    const GLushort indices[] = {0,1,2,0,2,3};
    GLuint buffers[2] = {};
    pglGenBuffers(2, buffers);
    pglBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    pglBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions, GL_STATIC_DRAW);
    pglVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    pglEnableVertexAttribArray(0);
    pglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    pglBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    const GLubyte texels[4][4] = {{255,0,0,255},{0,255,0,255},{0,0,255,255},{255,255,0,255}};
    GLuint texture = 0;
    pglGenTextures(1, &texture);
    pglBindTexture(GL_TEXTURE_2D, texture);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    pglUniform1i(pglGetUniformLocation(program, "tex"), 0);
    pglDisable(GL_DITHER);
    pglViewport(0, 0, size, size);
    const int coords[4][2] = {{72,72},{120,72},{72,120},{120,120}};
    bool framebuffer_pass = true;
    bool desktop_pass = true;
    for (int frame = 0; frame < 4; ++frame) {
        // Reversing the order gives each frame position and color pattern both treatments.
        const bool readback = argc == 2 ? frame >= 2 :
            ((frame == 0 || frame == 3) == readback_first);
        GLubyte expected[4][4];
        for (int i = 0; i < 4; ++i)
            memcpy(expected[i], texels[(i + frame) % 4], sizeof(expected[i]));
        printf("frame=%d readback=%d\n", frame + 1, readback);
        pglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, expected);
        pglClearColor(0, 0, 0, 1);
        pglClear(GL_COLOR_BUFFER_BIT);
        pglDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        GLenum error = pglGetError();
        printf("draw glError=0x%x\n", error);
        if (error)
            return 7;
        if (readback) {
            for (int i = 0; i < 4; ++i) {
                GLubyte pixel[4] = {};
                pglReadPixels(coords[i][0], coords[i][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
                error = pglGetError();
                printf("framebuffer %d,%d=%u,%u,%u,%u glError=0x%x\n",
                       coords[i][0], coords[i][1], pixel[0], pixel[1], pixel[2], pixel[3], error);
                framebuffer_pass &= !error && memcmp(pixel, expected[i], sizeof(pixel)) == 0;
            }
        }
        REQUIRE(peglSwapBuffers(display, surface))
        puts("eglSwapBuffers=EGL_TRUE");
        const HRESULT flushed = DwmFlush();
        printf("DwmFlush=0x%08lx\n", static_cast<unsigned long>(flushed));
        if (FAILED(flushed))
            return 8;

        HDC desktop = GetDC(nullptr);
        if (!desktop)
            return 8;
        bool matched = false;
        COLORREF pixels[4] = {};
        const ULONGLONG deadline = GetTickCount64() + 2000;
        do {
            pump_messages();
            matched = true;
            for (int i = 0; i < 4; ++i) {
                POINT point = {coords[i][0], size - 1 - coords[i][1]};
                if (!ClientToScreen(window, &point) || WindowFromPoint(point) != window) {
                    puts("desktop sample is occluded or unmapped");
                    ReleaseDC(nullptr, desktop);
                    return 8;
                }
                pixels[i] = GetPixel(desktop, point.x, point.y);
                matched &= pixels[i] == RGB(expected[i][0], expected[i][1], expected[i][2]);
            }
            if (!matched)
                Sleep(50);
        } while (!matched && GetTickCount64() < deadline);
        ReleaseDC(nullptr, desktop);
        for (int i = 0; i < 4; ++i) {
            printf("desktop %d,%d=%u,%u,%u expected=%u,%u,%u valid=%d\n",
                   left + coords[i][0], top + size - 1 - coords[i][1],
                   GetRValue(pixels[i]), GetGValue(pixels[i]), GetBValue(pixels[i]),
                   expected[i][0], expected[i][1], expected[i][2], pixels[i] != CLR_INVALID);
        }
        desktop_pass &= matched;
    }
    REQUIRE(peglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT))
    REQUIRE(peglDestroyContext(display, context))
    REQUIRE(peglDestroySurface(display, surface))
    REQUIRE(peglTerminate(display))
#undef REQUIRE
    DestroyWindow(window);
    printf("framebuffer=%s desktop=%s\n", framebuffer_pass ? "pass" : "fail",
           desktop_pass ? "pass" : "fail");
    return framebuffer_pass && desktop_pass ? 0 : 9;
}
