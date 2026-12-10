#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

static bool result(const char *step, unsigned long rc)
{
    std::printf("RESULT step=%s rc=0x%08lx\n", step, rc);
    return rc == 0;
}

static bool checked(const char *step, bool ok)
{
    const DWORD error = ok ? 0 : GetLastError();
    return result(step, ok ? 0 : error ? error : ERROR_GEN_FAILURE);
}

template<class T, class P> static T as_proc(P raw)
{
    T proc{};
    static_assert(sizeof(proc) == sizeof(raw));
    std::memcpy(&proc, &raw, sizeof(proc));
    return proc;
}

template<class T> static T gl_proc(const char *name)
{
    const PROC raw = wglGetProcAddress(name);
    const auto value = reinterpret_cast<intptr_t>(raw);
    return value > 3 || value < -1 ? as_proc<T>(raw) : nullptr;
}

static bool module_path(const char *label, HMODULE module)
{
    WCHAR path[32768]{};
    const DWORD count = module ? GetModuleFileNameW(module, path, ARRAYSIZE(path)) : 0;
    if (!count || count >= ARRAYSIZE(path)) return false;
    std::printf("RESULT step=%s path=%ls\n", label, path);
    return true;
}

static bool report_icd()
{
    const HMODULE nvidia = GetModuleHandleW(L"nvoglv64.dll");
    const HMODULE osvgpu = GetModuleHandleW(L"osvgpu-gl-icd.dll");
    const bool found = module_path("NVIDIA-ICD-loaded", nvidia);
    module_path("OSVGPU-ICD-loaded", osvgpu);

    const PROC extension = gl_proc<PROC>("glGenBuffers");
    HMODULE dispatch = nullptr;
    if (extension && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       as_proc<LPCWSTR>(extension), &dispatch))
        module_path("glGenBuffers-address-module", dispatch);

    return result("NVIDIA-ICD-loaded", found ? 0 : ERROR_MOD_NOT_FOUND);
}

// Public d3dkmthk.h ABI, also used by osvgpu_wgl_boundary.c. These are
// explicit diagnostic calls issued by this probe, separate from a hook trace.
struct OpenAdapter { HDC dc; UINT adapter; LUID luid; UINT source; };
struct QueryAdapter { UINT adapter; UINT type; void *data; UINT size; };
struct OpenGlInfo { WCHAR path[MAX_PATH]; ULONG version; ULONG flags; };
struct CloseAdapter { UINT adapter; };

static void report_adapter(HDC dc)
{
    const HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    auto open = as_proc<LONG (WINAPI *)(OpenAdapter *)>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc"));
    auto query = as_proc<LONG (WINAPI *)(const QueryAdapter *)>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
    auto close = as_proc<LONG (WINAPI *)(const CloseAdapter *)>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    if (!open || !query || !close) {
        result("D3DKMT-diagnostic-exports", ERROR_PROC_NOT_FOUND);
        return;
    }
    OpenAdapter request{dc, 0, {}, 0};
    const LONG opened = open(&request);
    std::printf("D3DKMT OpenAdapterFromHdc status=0x%08lx luid=%08lx:%08lx source=%u\n",
                static_cast<unsigned long>(opened), static_cast<unsigned long>(request.luid.HighPart),
                request.luid.LowPart, request.source);
    if (opened < 0) return;
    constexpr UINT umopenglinfo = 2;
    OpenGlInfo info{};
    const QueryAdapter args{request.adapter, umopenglinfo, &info, sizeof(info)};
    const LONG status = query(&args);
    std::printf("D3DKMT QueryAdapterInfo(UMOPENGLINFO) status=0x%08lx path=%.*ls version=%lu flags=0x%08lx\n",
                static_cast<unsigned long>(status), MAX_PATH, info.path, info.version, info.flags);
    const CloseAdapter release{request.adapter};
    std::printf("D3DKMT CloseAdapter status=0x%08lx\n", static_cast<unsigned long>(close(&release)));
}

static bool clear_readback()
{
    constexpr GLsizei size = 64;
    std::array<unsigned char, size * size * 4> pixels{};
    glViewport(0, 0, size, size);
    glDrawBuffer(GL_BACK);
    glReadBuffer(GL_BACK);
    glDisable(GL_DITHER);
    glClearColor(1.f, 0.f, 1.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!result("glClear", glGetError())) return false;
    glReadPixels(0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    if (!result("glReadPixels", glGetError())) return false;

    size_t matches = 0;
    for (size_t i = 0; i < pixels.size(); i += 4)
        matches += pixels[i] == 255 && pixels[i + 1] == 0 && pixels[i + 2] == 255;
    std::printf("RESULT step=clear-readback %s matches=%zu total=%zu first=%u,%u,%u,%u\n",
                matches == size * size ? "PASS" : "FAIL", matches, pixels.size() / 4,
                pixels[0], pixels[1], pixels[2], pixels[3]);
    return matches == size * size;
}

static bool cu_result(const char *step, int code)
{
    std::printf("CUDA step=%s CUresult=%d\n", step, code);
    return code == 0;
}

static void cuda_register_buffer()
{
    // Public cuda.h / cudaGL.h Driver API ABI, as used by cuda_gl_interop_682.
    using Device = int;
    using Context = struct CUctx_st *;
    using Resource = struct CUgraphicsResource_st *;
    enum DeviceList { all_devices = 1 };
    const auto gen = gl_proc<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind = gl_proc<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto data = gl_proc<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto remove = gl_proc<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    if (!result("CUDA-GL-buffer-entry-points", gen && bind && data && remove ? 0 : ERROR_PROC_NOT_FOUND))
        return;

    const HMODULE cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!checked("LoadLibraryEx(nvcuda.dll)", cuda != nullptr)) return;
    module_path("CUDA-module", cuda);
    const auto init = as_proc<int (WINAPI *)(unsigned)>(GetProcAddress(cuda, "cuInit"));
    const auto gl_devices = as_proc<int (WINAPI *)(unsigned *, Device *, unsigned, DeviceList)>(
        GetProcAddress(cuda, "cuGLGetDevices_v2"));
    const auto device_get = as_proc<int (WINAPI *)(Device *, int)>(GetProcAddress(cuda, "cuDeviceGet"));
    const auto create = as_proc<int (WINAPI *)(Context *, unsigned, Device)>(GetProcAddress(cuda, "cuCtxCreate_v2"));
    const auto destroy = as_proc<int (WINAPI *)(Context)>(GetProcAddress(cuda, "cuCtxDestroy_v2"));
    const auto register_buffer = as_proc<int (WINAPI *)(Resource *, GLuint, unsigned)>(
        GetProcAddress(cuda, "cuGraphicsGLRegisterBuffer"));
    const auto unregister_buffer = as_proc<int (WINAPI *)(Resource)>(
        GetProcAddress(cuda, "cuGraphicsUnregisterResource"));
    if (result("CUDA-driver-exports", init && device_get && create && destroy && register_buffer &&
               unregister_buffer ? 0 : ERROR_PROC_NOT_FOUND) && cu_result("cuInit", init(0))) {
        Device device{};
        unsigned count = 0;
        bool selected = gl_devices &&
            cu_result("cuGLGetDevices_v2", gl_devices(&count, &device, 1, all_devices)) && count > 0;
        if (!selected)
            selected = cu_result("cuDeviceGet(fallback)", device_get(&device, 0));
        Context context{};
        if (selected && cu_result("cuCtxCreate_v2", create(&context, 0, device))) {
            GLuint buffer = 0;
            const uint32_t zero[16]{};
            gen(1, &buffer);
            bind(GL_ARRAY_BUFFER, buffer);
            data(GL_ARRAY_BUFFER, sizeof(zero), zero, GL_STATIC_DRAW);
            if (result("glBufferData", glGetError())) {
                Resource resource{};
                if (cu_result("cuGraphicsGLRegisterBuffer", register_buffer(&resource, buffer, 0)))
                    cu_result("cuGraphicsUnregisterResource", unregister_buffer(resource));
            }
            if (buffer) remove(1, &buffer);
            cu_result("cuCtxDestroy_v2", destroy(context));
        }
    }
    FreeLibrary(cuda);
}

static bool check_gl(bool try_cuda)
{
    const auto vendor = reinterpret_cast<const char *>(glGetString(GL_VENDOR));
    const auto renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    const auto version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    std::printf("GL_VENDOR=%s\nGL_RENDERER=%s\nGL_VERSION=%s\n",
                vendor ? vendor : "(unavailable)", renderer ? renderer : "(unavailable)",
                version ? version : "(unavailable)");
    const bool module = report_icd();
    const bool nvidia = result("NVIDIA-vendor", vendor && std::strstr(vendor, "NVIDIA") ? 0 : ERROR_INVALID_DATA);
    const bool clear = clear_readback();
    if (try_cuda && nvidia && module && clear) cuda_register_buffer();
    else std::printf("CUDA step=cuGraphicsGLRegisterBuffer skipped=%s\n",
                     try_cuda ? "NVIDIA-GL-smoke-test-failed" : "option-disabled");
    return nvidia && module && clear && renderer && version;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool try_cuda = argc == 2 && std::strcmp(argv[1], "--cuda") == 0;
    if (argc != 1 && !try_cuda) {
        std::puts("usage: gl_probe_690.exe [--cuda]");
        return 2;
    }
    WNDCLASSW cls{};
    cls.style = CS_OWNDC;
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"OsVgpuGlProbe690";
    if (!checked("RegisterClassW", RegisterClassW(&cls) != 0)) return 1;
    const HWND window = CreateWindowW(cls.lpszClassName, L"GL probe", WS_POPUP,
                                      0, 0, 64, 64, nullptr, nullptr, cls.hInstance, nullptr);
    if (!checked("CreateWindowW", window != nullptr)) return 1;
    const HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR request{};
    request.nSize = sizeof(request);
    request.nVersion = 1;
    request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    request.iPixelType = PFD_TYPE_RGBA;
    request.cColorBits = 32;
    const int format = dc ? ChoosePixelFormat(dc, &request) : 0;
    HGLRC context = nullptr;
    bool ok = false;
    if (dc) report_adapter(dc);
    if (checked("ChoosePixelFormat", format != 0) && checked("SetPixelFormat", SetPixelFormat(dc, format, &request))) {
        context = wglCreateContext(dc);
        if (checked("wglCreateContext", context != nullptr) && checked("wglMakeCurrent", wglMakeCurrent(dc, context))) {
            ok = check_gl(try_cuda);
            ok = checked("wglMakeCurrent(NULL)", wglMakeCurrent(nullptr, nullptr)) && ok;
        }
    }
    if (context) ok = checked("wglDeleteContext", wglDeleteContext(context)) && ok;
    if (dc) ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts("D3DKMT hook tail unavailable (no linked hook library)");
    std::puts(ok ? "RESULT gl-probe-690 PASS" : "RESULT gl-probe-690 FAIL");
    return ok ? 0 : 1;
}
