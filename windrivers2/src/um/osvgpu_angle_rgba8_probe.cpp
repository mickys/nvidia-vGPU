// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_angle.h>
#include <GLES3/gl3.h>
#include <array>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "nvidia") && strcmp(argv[1], "warp"))) {
        fprintf(stderr, "usage: %s nvidia|warp\n", argv[0]);
        return 1;
    }
    const bool warp = strcmp(argv[1], "warp") == 0;
    constexpr DWORD search = LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
    if (!SetDefaultDllDirectories(search))
        return 2;
    const HMODULE egl = LoadLibraryExW(L"libEGL.dll", nullptr, search);
    const HMODULE gles = LoadLibraryExW(L"libGLESv2.dll", nullptr, search);
    if (!egl || !gles) {
        printf("ANGLE load failed win32=%lu\n", GetLastError());
        return 2;
    }

#define LOAD(module, name) \
    const auto name = reinterpret_cast<decltype(&::name)>(GetProcAddress(module, #name)); \
    if (!name) { puts("Missing export " #name); return 2; }
    LOAD(egl, eglGetProcAddress)
    LOAD(egl, eglGetError)
    LOAD(egl, eglInitialize)
    LOAD(egl, eglBindAPI)
    LOAD(egl, eglChooseConfig)
    LOAD(egl, eglGetConfigAttrib)
    LOAD(egl, eglCreatePbufferSurface)
    LOAD(egl, eglCreateContext)
    LOAD(egl, eglMakeCurrent)
    LOAD(egl, eglDestroyContext)
    LOAD(egl, eglDestroySurface)
    LOAD(egl, eglTerminate)
    LOAD(gles, glGetError)
    LOAD(gles, glGetString)
    LOAD(gles, glGetInternalformativ)
    LOAD(gles, glGetIntegerv)
    LOAD(gles, glCheckFramebufferStatus)
    LOAD(gles, glGetFramebufferAttachmentParameteriv)
#undef LOAD

    const auto get_platform_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    const auto query_display = reinterpret_cast<PFNEGLQUERYDISPLAYATTRIBEXTPROC>(
        eglGetProcAddress("eglQueryDisplayAttribEXT"));
    const auto query_device = reinterpret_cast<PFNEGLQUERYDEVICEATTRIBEXTPROC>(
        eglGetProcAddress("eglQueryDeviceAttribEXT"));
    if (!get_platform_display || !query_display || !query_device)
        return 2;

    const EGLint display_attrs[] = {
        EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
        EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE, warp ? EGL_PLATFORM_ANGLE_DEVICE_TYPE_D3D_WARP_ANGLE
                                                  : EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE,
        EGL_NONE,
    };
    const EGLDisplay display = get_platform_display(EGL_PLATFORM_ANGLE_ANGLE, EGL_DEFAULT_DISPLAY,
                                                       display_attrs);
#define REQUIRE_EGL(call) \
    if (!(call)) { printf("%s failed EGL error=0x%x\n", #call, eglGetError()); return 3; }
    REQUIRE_EGL(display != EGL_NO_DISPLAY)
    REQUIRE_EGL(eglInitialize(display, nullptr, nullptr))
    EGLAttrib egl_device = 0, d3d_device = 0;
    REQUIRE_EGL(query_display(display, EGL_DEVICE_EXT, &egl_device) && egl_device)
    REQUIRE_EGL(query_device(reinterpret_cast<EGLDeviceEXT>(egl_device), EGL_D3D11_DEVICE_ANGLE,
                             &d3d_device) && d3d_device)
    auto *device = reinterpret_cast<ID3D11Device *>(d3d_device);
    DXGI_ADAPTER_DESC desc = {};
    HRESULT hr;
    {
        // Release the DXGI interfaces while EGL still owns the D3D11 device.
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        hr = device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()));
        if (SUCCEEDED(hr))
            hr = dxgi->GetAdapter(adapter.GetAddressOf());
        if (SUCCEEDED(hr))
            hr = adapter->GetDesc(&desc);
    }
    if (FAILED(hr)) {
        printf("DXGI adapter lookup failed hr=0x%08lx\n", static_cast<unsigned long>(hr));
        return 4;
    }
    printf("mode=%s adapter=%04x:%04x luid=%08lx:%08lx feature_level=0x%x\n",
           argv[1], desc.VendorId, desc.DeviceId, static_cast<unsigned long>(desc.AdapterLuid.HighPart),
           desc.AdapterLuid.LowPart, static_cast<unsigned>(device->GetFeatureLevel()));
    if (desc.VendorId != (warp ? 0x1414u : 0x10deu) || desc.DeviceId != (warp ? 0x008cu : 0x26b1u))
        return 4;

    UINT support = 0;
    hr = device->CheckFormatSupport(DXGI_FORMAT_R8G8B8A8_UNORM, &support);
    printf("DXGI_FORMAT_R8G8B8A8_UNORM support hr=0x%08lx bits=0x%08x render_target=%u msaa_rt=%u\n",
           static_cast<unsigned long>(hr), support,
           unsigned(!!(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET)),
           unsigned(!!(support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET)));

    fflush(stdout);

    REQUIRE_EGL(eglBindAPI(EGL_OPENGL_ES_API))
    const EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_SAMPLE_BUFFERS, 0, EGL_NONE,
    };
    EGLConfig config = nullptr;
    EGLint count = 0;
    REQUIRE_EGL(eglChooseConfig(display, config_attrs, &config, 1, &count) && count > 0)
    for (EGLint attribute : {EGL_RED_SIZE, EGL_GREEN_SIZE, EGL_BLUE_SIZE, EGL_ALPHA_SIZE,
                             EGL_SAMPLE_BUFFERS}) {
        EGLint value = -1;
        REQUIRE_EGL(eglGetConfigAttrib(display, config, attribute, &value))
        if (value != (attribute == EGL_SAMPLE_BUFFERS ? 0 : 8)) {
            printf("Unexpected EGL config attr=0x%x value=%d\n", attribute, value);
            return 3;
        }
    }
    const EGLint surface_attrs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    const EGLint context_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attrs);
    REQUIRE_EGL(surface != EGL_NO_SURFACE)
    const EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attrs);
    REQUIRE_EGL(context != EGL_NO_CONTEXT)
    REQUIRE_EGL(eglMakeCurrent(display, surface, surface, context))
    printf("GL renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));

    GLint sample_count = -1;
    glGetInternalformativ(GL_RENDERBUFFER, GL_RGBA8, GL_NUM_SAMPLE_COUNTS, 1, &sample_count);
    const GLenum count_error = glGetError();
    printf("GL_RGBA8 GL_NUM_SAMPLE_COUNTS=%d gl_error=0x%x\n", sample_count, count_error);
    std::array<GLint, D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT> samples = {};
    GLenum samples_error = GL_NO_ERROR;
    if (count_error == GL_NO_ERROR && sample_count > 0 &&
        sample_count <= static_cast<GLint>(samples.size())) {
        glGetInternalformativ(GL_RENDERBUFFER, GL_RGBA8, GL_SAMPLES, sample_count, samples.data());
        samples_error = glGetError();
        printf("GL_RGBA8 GL_SAMPLES gl_error=0x%x values=", samples_error);
        for (GLint i = 0; i < sample_count; ++i)
            printf("%s%d", i ? "," : "", samples[i]);
        puts("");
    }

    const auto status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    GLint red = -1, green = -1, blue = -1, alpha = -1, sample_buffers = -1;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &red);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK, GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, &green);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK, GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, &blue);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alpha);
    glGetIntegerv(GL_SAMPLE_BUFFERS, &sample_buffers);
    const auto fbo_error = glGetError();
    const auto removal = device->GetDeviceRemovedReason();
    printf("FBO0 status=0x%x rgba_bits=%d,%d,%d,%d sample_buffers=%d gl_error=0x%x device_removed=0x%08lx\n",
           status, red, green, blue, alpha, sample_buffers, fbo_error,
           static_cast<unsigned long>(removal));

    fflush(stdout);

    REQUIRE_EGL(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT))
    REQUIRE_EGL(eglDestroyContext(display, context))
    REQUIRE_EGL(eglDestroySurface(display, surface))
    REQUIRE_EGL(eglTerminate(display))
#undef REQUIRE_EGL
    return FAILED(hr) || count_error || samples_error || sample_count < 0 ||
           sample_count > static_cast<GLint>(samples.size()) ||
           status != GL_FRAMEBUFFER_COMPLETE || fbo_error || FAILED(removal) ||
           red != 8 || green != 8 || blue != 8 || alpha != 8 || sample_buffers != 0 ? 5 : 0;
}
