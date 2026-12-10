#include <windows.h>
#include <d3d11.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <wrl/client.h>

#ifdef OSVGPU_WGL_DX_FIXTURE
#include "../src/um/osvgpu_gl_icd.cpp"
#define GL_SLOT(name, slot) reinterpret_cast<decltype(&::name)>(dispatch().slots[slot])
#define glClear GL_SLOT(glClear, OSVGPU_GL_CLEAR)
#define glClearColor GL_SLOT(glClearColor, OSVGPU_GL_CLEAR_COLOR)
#define glDrawArrays GL_SLOT(glDrawArrays, OSVGPU_GL_DRAW_ARRAYS)
#define glGenTextures GL_SLOT(glGenTextures, OSVGPU_GL_GEN_TEXTURES)
#define glGetError GL_SLOT(glGetError, OSVGPU_GL_GET_ERROR)
#define glGetString GL_SLOT(glGetString, OSVGPU_GL_GET_STRING)
#define glReadPixels GL_SLOT(glReadPixels, OSVGPU_GL_READ_PIXELS)
#define glViewport GL_SLOT(glViewport, OSVGPU_GL_VIEWPORT)
#define wglGetProcAddress DrvGetProcAddress
#endif

using Microsoft::WRL::ComPtr;

static bool report(const char *step, long rc)
{
    std::printf("RESULT step=%s rc=0x%08lx\n", step, static_cast<unsigned long>(rc));
    return rc == 0;
}

static bool wgl_result(const char *step, bool ok)
{
    const DWORD error = ok ? 0 : GetLastError();
    return report(step, ok ? 0 : error ? error : ERROR_GEN_FAILURE);
}

template<class T> static T proc(const char *name)
{
    const PROC raw = wglGetProcAddress(name);
    const auto value = reinterpret_cast<intptr_t>(raw);
    T fn = nullptr;
    if (value > 3 || value < -1) std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

#define DX_PROCS(X) \
    X(PFNWGLDXOPENDEVICENVPROC, wglDXOpenDeviceNV) \
    X(PFNWGLDXREGISTEROBJECTNVPROC, wglDXRegisterObjectNV) \
    X(PFNWGLDXLOCKOBJECTSNVPROC, wglDXLockObjectsNV) \
    X(PFNWGLDXUNLOCKOBJECTSNVPROC, wglDXUnlockObjectsNV) \
    X(PFNWGLDXUNREGISTEROBJECTNVPROC, wglDXUnregisterObjectNV) \
    X(PFNWGLDXCLOSEDEVICENVPROC, wglDXCloseDeviceNV) \
    X(PFNWGLDXOBJECTACCESSNVPROC, wglDXObjectAccessNV) \
    X(PFNWGLDXSETRESOURCESHAREHANDLENVPROC, wglDXSetResourceShareHandleNV)

#define GL_PROCS(X) \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
    X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
    X(PFNGLGENBUFFERSPROC, glGenBuffers) \
    X(PFNGLBINDBUFFERPROC, glBindBuffer) \
    X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
    X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    X(PFNGLCREATESHADERPROC, glCreateShader) \
    X(PFNGLSHADERSOURCEPROC, glShaderSource) \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
    X(PFNGLATTACHSHADERPROC, glAttachShader) \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
    X(PFNGLUSEPROGRAMPROC, glUseProgram)

struct EntryPoints {
#define MEMBER(type, name) type name = nullptr;
    DX_PROCS(MEMBER)
    GL_PROCS(MEMBER)
#undef MEMBER
};

static bool check_extensions(HDC dc, bool enabled)
{
    const auto arb = proc<PFNWGLGETEXTENSIONSSTRINGARBPROC>("wglGetExtensionsStringARB");
    const auto ext = proc<PFNWGLGETEXTENSIONSSTRINGEXTPROC>("wglGetExtensionsStringEXT");
    const char *names = arb ? arb(dc) : nullptr;
    const char *other = ext ? ext() : nullptr;
    if (!report("wglGetExtensionsStringARB/EXT", names && other && !std::strcmp(names, other) ? 0 : ERROR_NOT_SUPPORTED))
        return false;
    bool correct = (std::strstr(names, " WGL_NV_DX_interop ") != nullptr) == enabled &&
                   (std::strstr(names, " WGL_NV_DX_interop2") != nullptr) == enabled;
#define EXPOSED(type, name) correct &= (proc<type>(#name) != nullptr) == enabled;
    DX_PROCS(EXPOSED)
#undef EXPOSED
    return report(enabled ? "extensions-present" : "extensions-absent", correct ? 0 : ERROR_INVALID_DATA);
}

static bool load_entries(EntryPoints &api)
{
    bool ok = true;
#define GET(type, name) api.name = proc<type>(#name); if (!api.name) ok = report(#name, ERROR_PROC_NOT_FOUND);
    DX_PROCS(GET)
    GL_PROCS(GET)
#undef GET
    return report("load-entry-points", ok ? 0 : ERROR_PROC_NOT_FOUND);
}

static bool setup_program(const EntryPoints &api)
{
    const char *sources[] = {
        "#version 330 core\nlayout(location=0) in vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}",
        "#version 330 core\nout vec4 c;void main(){c=vec4(0.,1.,0.,1.);}",
    };
    const GLenum types[] = {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER};
    const GLuint program = api.glCreateProgram();
    for (unsigned i = 0; i < 2; ++i) {
        const GLuint shader = api.glCreateShader(types[i]);
        api.glShaderSource(shader, 1, &sources[i], nullptr);
        api.glCompileShader(shader);
        GLint status = GL_FALSE;
        api.glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
        if (!report(i ? "compile-fragment" : "compile-vertex", status == GL_TRUE ? 0 : ERROR_INVALID_DATA))
            return false;
        api.glAttachShader(program, shader);
    }
    api.glLinkProgram(program);
    GLint linked = GL_FALSE;
    api.glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!report("link-program", linked == GL_TRUE ? 0 : ERROR_INVALID_DATA)) return false;
    api.glUseProgram(program);
    return report("glUseProgram", glGetError());
}

constexpr UINT tex_width = 32, tex_height = 16;
struct Vertices {
    GLfloat xy[6] = {-.75f, -.75f, .75f, -.75f, 0.f, -.125f};
    uint32_t marker = 0x1265ab7d;
};
constexpr uint32_t written_marker = 0x82c4e6a1;

static bool render(const EntryPoints &api, GLuint image, GLuint vbo, GLenum type)
{
    GLuint framebuffer = 0, vao = 0;
    api.glGenFramebuffers(1, &framebuffer);
    api.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    if (type == GL_RENDERBUFFER)
        api.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, image);
    else
        api.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image, 0);
    if (!report("attach-to-FBO", glGetError()) ||
        !report("glCheckFramebufferStatus",
                api.glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE ? 0 : ERROR_INVALID_DATA))
        return false;
    glViewport(0, 0, tex_width, tex_height);

    // Check an asymmetric D3D seed before the clear, including the row origin.
    uint32_t bottom = 0, top = 0;
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bottom);
    glReadPixels(0, tex_height - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &top);
    if (!report("glReadPixels", glGetError()) ||
        !report("compare-lock-import", bottom == 0xffff0000u && top == 0xff00ffffu ? 0 : ERROR_CRC))
        return false;

    glClearColor(1.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!report("glClear", glGetError()) || !setup_program(api)) return false;
    api.glGenVertexArrays(1, &vao);
    api.glBindVertexArray(vao);
    api.glBindBuffer(GL_ARRAY_BUFFER, vbo);
    api.glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    api.glEnableVertexAttribArray(0);
    if (!report("bind-imported-vertex-buffer", glGetError())) return false;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!report("glDrawArrays", glGetError())) return false;
    api.glBufferSubData(GL_ARRAY_BUFFER, offsetof(Vertices, marker), sizeof(written_marker), &written_marker);
    return report("glBufferSubData", glGetError());
}

static bool validate(ID3D11Device *device, ID3D11DeviceContext *queue,
                     ID3D11Texture2D *image, ID3D11Buffer *buffer)
{
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (!report("CreateTexture2D(staging)", device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    queue->CopyResource(staging.Get(), image);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!report("Map(texture)", queue->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const auto pixel = [&](unsigned x, unsigned y) {
        uint32_t value = 0;
        std::memcpy(&value, static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch + x * 4, 4);
        return value;
    };
    const uint32_t red = bgra ? 0xffff0000 : 0xff0000ff;
    const bool texture_ok = pixel(0, 0) == red && pixel(tex_width / 2, 2) == red &&
        pixel(tex_width / 2, 11) == 0xff00ff00 && pixel(0, 11) == red;
    queue->Unmap(staging.Get(), 0);
    const bool pixels_ok = report("compare-texture", texture_ok ? 0 : ERROR_CRC);

    D3D11_BUFFER_DESC bdesc{};
    buffer->GetDesc(&bdesc);
    bdesc.Usage = D3D11_USAGE_STAGING;
    bdesc.BindFlags = 0;
    bdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> buffer_readback;
    if (!report("CreateBuffer(staging)", device->CreateBuffer(&bdesc, nullptr, &buffer_readback))) return false;
    queue->CopyResource(buffer_readback.Get(), buffer);
    if (!report("Map(buffer)", queue->Map(buffer_readback.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    Vertices expected, received;
    expected.marker = written_marker;
    std::memcpy(&received, mapped.pData, sizeof(received));
    queue->Unmap(buffer_readback.Get(), 0);
    return report("compare-buffer", received.marker == expected.marker &&
                  !std::memcmp(received.xy, expected.xy, sizeof(received.xy)) ? 0 : ERROR_CRC) && pixels_ok;
}

static bool exercise(HDC dc, ID3D11Device *device, ID3D11DeviceContext *queue, bool renderbuffer)
{
    if (!check_extensions(dc, true)) return false;
    EntryPoints api;
    if (!load_entries(api)) return false;
    const GLenum type = renderbuffer ? GL_RENDERBUFFER : GL_TEXTURE_2D;
    GLuint image = 0, vbo = 0;
    if (renderbuffer) api.glGenRenderbuffers(1, &image);
    else glGenTextures(1, &image);
    api.glGenBuffers(1, &vbo);
    if (!report("generate-GL-names", glGetError())) return false;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = tex_width;
    desc.Height = tex_height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = renderbuffer ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_DEFAULT;
    uint32_t seed[tex_width * tex_height];
    for (UINT y = 0; y < tex_height; ++y)
        for (UINT x = 0; x < tex_width; ++x)
            seed[y * tex_width + x] = y == 0 ? (renderbuffer ? 0xff00ffffu : 0xffffff00u)
                                            : (renderbuffer ? 0xffff0000u : 0xff0000ffu);
    const D3D11_SUBRESOURCE_DATA initial{seed, tex_width * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    if (!report("CreateTexture2D", device->CreateTexture2D(&desc, &initial, &texture))) return false;
    const Vertices vertices;
    D3D11_BUFFER_DESC bdesc{};
    bdesc.ByteWidth = sizeof(vertices);
    bdesc.Usage = D3D11_USAGE_DEFAULT;
    bdesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    const D3D11_SUBRESOURCE_DATA vertex_data{&vertices, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    if (!report("CreateBuffer", device->CreateBuffer(&bdesc, &vertex_data, &buffer))) return false;

    const HANDLE opened = api.wglDXOpenDeviceNV(device);
    if (!wgl_result("wglDXOpenDeviceNV", opened != nullptr)) return false;
    bool ok = wgl_result("wglDXSetResourceShareHandleNV", api.wglDXSetResourceShareHandleNV(texture.Get(), nullptr));
    HANDLE objects[] = {
        api.wglDXRegisterObjectNV(opened, texture.Get(), image, type, WGL_ACCESS_READ_WRITE_NV), nullptr
    };
    ok = wgl_result("wglDXRegisterObjectNV(image)", objects[0] != nullptr) && ok;
    objects[1] = api.wglDXRegisterObjectNV(opened, buffer.Get(), vbo, GL_NONE, WGL_ACCESS_READ_WRITE_NV);
    ok = wgl_result("wglDXRegisterObjectNV(buffer)", objects[1] != nullptr) && ok;

#ifdef OSVGPU_WGL_DX_FIXTURE
    if (ok) {
        HANDLE duplicate[] = {objects[0], objects[0]};
        const BOOL locked = api.wglDXLockObjectsNV(opened, 2, duplicate);
        ok = report("reject-duplicate-batch", !locked && GetLastError() == ERROR_INVALID_DATA ? 0 : ERROR_INVALID_DATA);
    }
#endif
    const bool locked = ok && wgl_result("wglDXLockObjectsNV", api.wglDXLockObjectsNV(opened, 2, objects));
    ok = locked && render(api, image, vbo, type);
#ifdef OSVGPU_WGL_DX_FIXTURE
    if (locked) {
        const BOOL changed = api.wglDXObjectAccessNV(objects[0], WGL_ACCESS_READ_ONLY_NV);
        ok = report("reject-access-change-while-locked",
                    !changed && GetLastError() == ERROR_BUSY ? 0 : ERROR_INVALID_DATA) && ok;
    }
#endif
    if (locked)
        ok = wgl_result("wglDXUnlockObjectsNV", api.wglDXUnlockObjectsNV(opened, 2, objects)) && ok;
    if (ok) ok = validate(device, queue, texture.Get(), buffer.Get());
    if (objects[1]) ok = wgl_result("wglDXUnregisterObjectNV(buffer)", api.wglDXUnregisterObjectNV(opened, objects[1])) && ok;
    if (objects[0]) ok = wgl_result("wglDXUnregisterObjectNV(image)", api.wglDXUnregisterObjectNV(opened, objects[0])) && ok;
    return wgl_result("wglDXCloseDeviceNV", api.wglDXCloseDeviceNV(opened)) && ok;
}

static bool run_context(HWND window, HDC dc, bool renderbuffer)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> queue;
#ifdef OSVGPU_WGL_DX_FIXTURE
    constexpr auto driver_type = D3D_DRIVER_TYPE_WARP;
#else
    constexpr auto driver_type = D3D_DRIVER_TYPE_HARDWARE;
#endif
    if (!report("D3D11CreateDevice", D3D11CreateDevice(nullptr, driver_type, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &queue)))
        return false;

#ifdef OSVGPU_WGL_DX_FIXTURE
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapter_desc{};
    if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&adapter_desc))) return false;
    Backend backend(1, adapter_desc.AdapterLuid, ERROR_SUCCESS);
    const HANDLE generation = reinterpret_cast<HANDLE>(uintptr_t(1));
    Drawable drawable(window, generation);
    if (!SetPropW(window, window_generation_property, generation) ||
        !SetPropW(window, drawable_property, &drawable)) return false;
    DXGI_SWAP_CHAIN_DESC swap{};
    swap.BufferDesc.Width = swap.BufferDesc.Height = 64;
    swap.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swap.SampleDesc.Count = swap.BufferCount = 1;
    swap.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap.Windowed = TRUE;
    swap.OutputWindow = window;
    if (!report("fixture-GL-D3D11-device", D3D11CreateDeviceAndSwapChain(nullptr, driver_type, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        &swap, &drawable.swap, &drawable.device, nullptr, &drawable.immediate))) return false;
    drawable.width = drawable.height = 64;
    drawable.tried_device = true;
    drawable.device_error = ERROR_SUCCESS;
    D3D11_TEXTURE2D_DESC sentinel{};
    sentinel.Width = sentinel.Height = sentinel.MipLevels = sentinel.ArraySize = sentinel.SampleDesc.Count = 1;
    sentinel.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (FAILED(drawable.device->CreateTexture2D(&sentinel, nullptr, &drawable.readback))) return false;
    Context ctx(dc, 1);
    ctx.core = true;
    ctx.list_space = new ListSpace;
    ctx.backend = &backend;
    ctx.drawable = &drawable;
    current = &ctx;
    const bool ok = OSVGPU_INTERNAL_INTEROP_BACKING
        ? exercise(dc, device.Get(), queue.Get(), renderbuffer) : check_extensions(dc, false);
    current = nullptr;
    RemovePropW(window, drawable_property);
    RemovePropW(window, window_generation_property);
    return ok;
#else
    (void)window;
    HGLRC legacy = wglCreateContext(dc);
    if (!wgl_result("wglCreateContext", legacy != nullptr)) return false;
    bool ok = wgl_result("wglMakeCurrent(legacy)", wglMakeCurrent(dc, legacy));
    const auto create = ok ? proc<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB") : nullptr;
    const int attributes[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                              WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0};
    HGLRC core = create ? create(dc, nullptr, attributes) : nullptr;
    ok = wgl_result("wglCreateContextAttribsARB", core != nullptr) && ok;
    if (ok) ok = wgl_result("wglMakeCurrent(core)", wglMakeCurrent(dc, core));
    if (ok) {
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        std::printf("RESULT step=GL_RENDERER value=%s\n", renderer ? renderer : "(unavailable)");
        ok = exercise(dc, device.Get(), queue.Get(), renderbuffer);
    }
    ok = wgl_result("wglMakeCurrent(NULL)", wglMakeCurrent(nullptr, nullptr)) && ok;
    if (core) ok = wgl_result("wglDeleteContext(core)", wglDeleteContext(core)) && ok;
    return wgl_result("wglDeleteContext(legacy)", wglDeleteContext(legacy)) && ok;
#endif
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool renderbuffer = argc == 2 && !std::strcmp(argv[1], "--renderbuffer");
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OsVgpuGlDxInterop";
    if (!wgl_result("RegisterClass", RegisterClassW(&wc) != 0)) return 1;
    const HWND window = CreateWindowW(wc.lpszClassName, L"GL DX interop", WS_POPUP,
                                      0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!wgl_result("CreateWindow", window != nullptr)) return 1;
    const HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
#ifdef OSVGPU_WGL_DX_FIXTURE
    pfd = describe_pixel_format(1);
    const int format = dc ? 1 : 0;
#else
    const int format = dc ? ChoosePixelFormat(dc, &pfd) : 0;
#endif
    const bool ok = wgl_result("ChoosePixelFormat", format != 0) &&
                    wgl_result("SetPixelFormat", SetPixelFormat(dc, format, &pfd)) &&
                    run_context(window, dc, renderbuffer);
    if (dc) ReleaseDC(window, dc);
    DestroyWindow(window);
    puts(ok ? "RESULT gl-dx-interop PASS" : "RESULT gl-dx-interop FAIL");
    return ok ? 0 : 1;
}
