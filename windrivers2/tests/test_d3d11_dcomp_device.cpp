// SPDX-License-Identifier: MIT
// Card #586: what Edge's GPU process does when it starts, one step at a time.
//
// Edge (ANGLE on D3D11) makes a device on the Open Source vGPU adapter, asks
// DirectComposition for a device on it, and then finds the D3D11 device
// removed: chrome_debug.log has "DCompositionCreateDevice3 failed ...
// (0x887A0005)" and ANGLE's testDeviceLost reports the same reason.
//
// The rule judged by (Microsoft documentation): DCompositionCreateDevice,
// DCompositionCreateDevice2 and DCompositionCreateDevice3 return S_OK when
// given a DXGI device, and ID3D11Device::GetDeviceRemovedReason returns S_OK
// while the device has not been removed. So every call here must succeed and
// the removed reason must stay S_OK after each of them.
//
// The parent starts one child process per case, so that a case cannot spoil
// the next one, and prints what the child printed. A case makes one device
// the way ANGLE does (D3D_DRIVER_TYPE_UNKNOWN on the adapter, feature levels
// 11_1, 11_0, 10_1, 10_0, 9_3 and again without 11_1 on E_INVALIDARG) and then
// does its steps. After every step it prints the HRESULT and the removed
// reason:
//
//   step <case> <name> hr=0x........ removed=0x........
//
// Cases (each with creation flags 0 and D3D11_CREATE_DEVICE_BGRA_SUPPORT):
//   device        nothing but the device
//   dcomp-null    DCompositionCreateDevice3(nullptr): no rendering device
//   dcomp1        DCompositionCreateDevice(IDXGIDevice, IDCompositionDevice)
//   dcomp2        DCompositionCreateDevice2(IDXGIDevice, IDCompositionDesktopDevice)
//   dcomp3        DCompositionCreateDevice3(IDXGIDevice, IDCompositionDesktopDevice),
//                 the call Edge makes
//   dcomp3-d3d    DCompositionCreateDevice3(ID3D11Device, IDCompositionDevice)
//   pieces        calls a compositor may make on the device, one by one: a
//                 flush, multithread protection, a BGRA render target, legacy
//                 and NT shared BGRA textures opened again on the same device,
//                 an event query, a composition swap chain
//   angle         (flags 0 only, printed but not judged) Edge's own ANGLE: libEGL.dll from the Edge
//                 folder makes the D3D11 device as it does in the GPU process
//                 (eglInitialize on the default display), then a context and
//                 a 16x16 pbuffer are made current and cleared, and then
//                 DCompositionCreateDevice3 is called on ANGLE's device
//   shader        (flags 0 only) a vertex and a pixel shader are created, then
//                 DCompositionCreateDevice3
//   shader-msonly (flags 0 only) the same after the process turns on the
//                 mitigation Edge's GPU process sandbox uses,
//                 SetProcessMitigationPolicy(ProcessSignaturePolicy,
//                 MicrosoftSignedOnly). It is set after the device exists and
//                 before the first shader, so a driver that loads a DLL which
//                 Microsoft did not sign at its first shader is refused the
//                 load (0x80070241). The device must still not be removed.
// and, with flags 0 only:
//   device-low, dcomp3-low, shader-low
//                 those cases in a low integrity child (the GPU process
//                 sandbox lowers its integrity level)
//   dcomp3-warp   dcomp3 on WARP, for comparison only
//
// A trace build of the driver without an ETW session writes its DDI trace to
// C:\ProgramData\osvgpu\trace\<exe>-<pid>.log when that folder exists. The
// parent makes the folder, gives it a low integrity label so that the low
// integrity child can write there too, and prints the last 150 lines of each
// child's file, and before those only the SetErrorCb, rejected, refused and
// failed lines, as "trace <case> <line>".
//
// Usage: test_d3d11_dcomp_device [--case <name> --flags <0|bgra>]
// Exit 0: every judged step passed. 1: a step failed. 2: setup failure.
#include <windows.h>
#include <d3d11_1.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <sddl.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "native_harness/d3d.h"

namespace {

const GUID iid_dcomp_device =
    {0xc37ea93a, 0xe7aa, 0x450d, {0xb1, 0x6f, 0x97, 0x46, 0xcb, 0x04, 0x07, 0xf3}};
const GUID iid_dcomp_desktop_device =
    {0x5f4633fe, 0x1e08, 0x4cb8, {0x8c, 0x75, 0xce, 0x24, 0x33, 0x3f, 0x56, 0x02}};

typedef HRESULT (WINAPI *dcomp_create)(IUnknown *, REFIID, void **);

const char *case_name = "";
ID3D11Device *device;
ID3D11DeviceContext *context;
unsigned failures;

unsigned long removed()
{
    return device ? static_cast<unsigned long>(device->GetDeviceRemovedReason()) : 0;
}

// Prints one step. A judged step fails when the call failed or the device is
// removed after it.
bool step(const char *name, HRESULT hr, bool judged = true)
{
    const unsigned long reason = removed();
    printf("step %s %s hr=0x%08lx removed=0x%08lx\n", case_name, name,
        static_cast<unsigned long>(hr), reason);
    fflush(stdout);
    const bool good = SUCCEEDED(hr) && reason == 0;
    if (judged && !good) ++failures;
    return good;
}

HRESULT create_device(probe_adapter kind, UINT flags)
{
    static const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3,
    };
    HRESULT hr = probe_d3d11_create(kind, flags, levels, ARRAYSIZE(levels), &device, &context);
    if (hr == E_INVALIDARG)
        hr = probe_d3d11_create(kind, flags, levels + 1, ARRAYSIZE(levels) - 1, &device, &context);
    return hr;
}

HRESULT dcomp(const char *function, IUnknown *rendering, REFIID iid)
{
    HMODULE module = LoadLibraryW(L"dcomp.dll");
    if (!module) return HRESULT_FROM_WIN32(GetLastError());
    const auto create = reinterpret_cast<dcomp_create>(
        reinterpret_cast<void *>(GetProcAddress(module, function)));
    if (!create) return HRESULT_FROM_WIN32(GetLastError());
    IUnknown *made = nullptr;
    const HRESULT hr = create(rendering, iid, reinterpret_cast<void **>(&made));
    // The composition device is kept until the process ends, as in Edge.
    return hr;
}

void pieces()
{
    context->Flush();
    step("Flush", S_OK);

    ID3D10Multithread *multithread = nullptr;
    HRESULT hr = context->QueryInterface(__uuidof(ID3D10Multithread),
        reinterpret_cast<void **>(&multithread));
    if (SUCCEEDED(hr)) multithread->SetMultithreadProtected(TRUE);
    step("SetMultithreadProtected", hr);

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = 256;
    desc.Height = 256;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D *plain = nullptr;
    step("CreateTexture2D.bgra", device->CreateTexture2D(&desc, nullptr, &plain));
    if (plain) {
        ID3D11RenderTargetView *view = nullptr;
        if (step("CreateRenderTargetView.bgra", device->CreateRenderTargetView(plain, nullptr, &view))) {
            const float colour[4] = {0.25f, 0.5f, 0.75f, 1.0f};
            context->ClearRenderTargetView(view, colour);
            context->Flush();
            step("Clear.bgra", S_OK);
        }
    }

    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    ID3D11Texture2D *shared = nullptr;
    if (step("CreateTexture2D.shared", device->CreateTexture2D(&desc, nullptr, &shared))) {
        IDXGIResource *resource = nullptr;
        HANDLE handle = nullptr;
        hr = shared->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void **>(&resource));
        if (SUCCEEDED(hr)) hr = resource->GetSharedHandle(&handle);
        if (step("GetSharedHandle", hr)) {
            ID3D11Texture2D *opened = nullptr;
            step("OpenSharedResource", device->OpenSharedResource(handle,
                __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&opened)));
        }
    }

    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ID3D11Texture2D *nt = nullptr;
    if (step("CreateTexture2D.shared_nt", device->CreateTexture2D(&desc, nullptr, &nt))) {
        IDXGIResource1 *resource = nullptr;
        HANDLE handle = nullptr;
        hr = nt->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void **>(&resource));
        if (SUCCEEDED(hr))
            hr = resource->CreateSharedHandle(nullptr,
                DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle);
        if (step("CreateSharedHandle", hr)) {
            ID3D11Device1 *device1 = nullptr;
            ID3D11Texture2D *opened = nullptr;
            hr = device->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void **>(&device1));
            if (SUCCEEDED(hr))
                hr = device1->OpenSharedResource1(handle, __uuidof(ID3D11Texture2D),
                    reinterpret_cast<void **>(&opened));
            step("OpenSharedResource1", hr);
        }
    }

    D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *query = nullptr;
    if (step("CreateQuery.event", device->CreateQuery(&query_desc, &query))) {
        context->End(query);
        context->Flush();
        BOOL done = FALSE;
        hr = S_FALSE;
        for (unsigned i = 0; i < 2000 && hr == S_FALSE; ++i) {
            hr = context->GetData(query, &done, sizeof(done), 0);
            if (hr == S_FALSE) Sleep(1);
        }
        step("GetData.event", hr == S_FALSE ? HRESULT_FROM_WIN32(WAIT_TIMEOUT) : hr);
    }

    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory2 *factory = nullptr;
    hr = device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi));
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(&factory));
    if (step("GetParent.factory2", hr)) {
        DXGI_SWAP_CHAIN_DESC1 chain = {};
        chain.Width = 256;
        chain.Height = 256;
        chain.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        chain.SampleDesc.Count = 1;
        chain.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        chain.BufferCount = 2;
        chain.Scaling = DXGI_SCALING_STRETCH;
        chain.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        chain.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        IDXGISwapChain1 *swap = nullptr;
        if (step("CreateSwapChainForComposition",
                factory->CreateSwapChainForComposition(device, &chain, nullptr, &swap)))
            step("Present.composition", swap->Present(0, 0));
    }
}

// Edge's ANGLE, found under Program Files.
HMODULE load_edge(const wchar_t *dll)
{
    static const wchar_t *const roots[] = {
        L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application",
        L"C:\\Program Files\\Microsoft\\Edge\\Application",
    };
    for (const wchar_t *root : roots) {
        wchar_t pattern[MAX_PATH];
        swprintf(pattern, MAX_PATH, L"%ls\\*", root);
        WIN32_FIND_DATAW found;
        HANDLE find = FindFirstFileW(pattern, &found);
        if (find == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || found.cFileName[0] == L'.') continue;
            wchar_t path[MAX_PATH * 2];
            swprintf(path, MAX_PATH * 2, L"%ls\\%ls\\%ls", root, found.cFileName, dll);
            HMODULE module = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            if (!module) printf("load %ls error=%lu\n", path, GetLastError());
            if (module) {
                printf("loaded %ls\n", path);
                FindClose(find);
                return module;
            }
        } while (FindNextFileW(find, &found));
        FindClose(find);
    }
    return nullptr;
}

int angle_case()
{
    typedef void *(WINAPI *get_proc)(const char *);
    typedef void *(WINAPI *get_display)(unsigned, void *, const int *);
    typedef unsigned (WINAPI *initialize)(void *, int *, int *);
    typedef int (WINAPI *get_error)();
    typedef unsigned (WINAPI *query_attrib)(void *, int, intptr_t *);
    typedef unsigned (WINAPI *choose_config)(void *, const int *, void **, int, int *);
    typedef void *(WINAPI *create_context)(void *, void *, void *, const int *);
    typedef void *(WINAPI *create_pbuffer)(void *, void *, const int *);
    typedef unsigned (WINAPI *make_current)(void *, void *, void *, void *);
    typedef const unsigned char *(WINAPI *get_string)(unsigned);
    typedef void (WINAPI *clear_color)(float, float, float, float);
    typedef void (WINAPI *clear)(unsigned);
    typedef void (WINAPI *finish)();

    HMODULE gles = load_edge(L"libGLESv2.dll");
    HMODULE egl = load_edge(L"libEGL.dll");
    if (!egl || !gles) {
        printf("step angle load not run: Edge libEGL.dll or libGLESv2.dll not found error=%lu\n", GetLastError());
        return 2;
    }
#define EGL_FN(type, name) const auto name = reinterpret_cast<type>(reinterpret_cast<void *>(GetProcAddress(egl, #name)))
    EGL_FN(get_proc, eglGetProcAddress);
    EGL_FN(initialize, eglInitialize);
    EGL_FN(get_error, eglGetError);
    EGL_FN(choose_config, eglChooseConfig);
    EGL_FN(create_context, eglCreateContext);
    EGL_FN(create_pbuffer, eglCreatePbufferSurface);
    EGL_FN(make_current, eglMakeCurrent);
#undef EGL_FN
    if (!eglGetProcAddress || !eglInitialize || !eglGetError || !eglChooseConfig ||
        !eglCreateContext || !eglCreatePbufferSurface || !eglMakeCurrent) return 2;
    const auto platform_display = reinterpret_cast<get_display>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    const auto display_attrib = reinterpret_cast<query_attrib>(eglGetProcAddress("eglQueryDisplayAttribEXT"));
    const auto device_attrib = reinterpret_cast<query_attrib>(eglGetProcAddress("eglQueryDeviceAttribEXT"));
    if (!platform_display || !display_attrib || !device_attrib) return 2;

    // EGL_PLATFORM_ANGLE_TYPE_ANGLE = D3D11, hardware device.
    const int display_attributes[] = {0x3203, 0x3208, 0x3209, 0x320A, 0x3038};
    void *display = platform_display(0x3202, nullptr, display_attributes);
    int major = 0, minor = 0;
    if (!display || !eglInitialize(display, &major, &minor)) {
        printf("step angle eglInitialize failed egl=0x%x\n", eglGetError());
        return 1;
    }
    intptr_t egl_device = 0, d3d = 0;
    if (!display_attrib(display, 0x322C, &egl_device) ||
        !device_attrib(reinterpret_cast<void *>(egl_device), 0x33A1, &d3d) || !d3d) {
        printf("step angle EGL_D3D11_DEVICE_ANGLE failed egl=0x%x\n", eglGetError());
        return 1;
    }
    device = reinterpret_cast<ID3D11Device *>(d3d);
    device->GetImmediateContext(&context);
    printf("step angle eglInitialize egl=%d.%d level=0x%x flags=0x%x\n", major, minor,
        device->GetFeatureLevel(), device->GetCreationFlags());
    step("GetDeviceRemovedReason.after_eglInitialize", S_OK);

    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *adapter = nullptr;
    DXGI_ADAPTER_DESC desc = {};
    HRESULT hr = device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi));
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetDesc(&desc);
    printf("step angle adapter=\"%ls\" vendor=0x%04x device=0x%04x\n", desc.Description,
        desc.VendorId, desc.DeviceId);
    if (!step("QI.IDXGIDevice", hr)) return 1;
    if (!probe_adapter_matches(PROBE_OURS, desc.Description, desc.VendorId, desc.DeviceId, false)) {
        puts("step angle not run: ANGLE chose another adapter");
        return 2;
    }

    // RGBA8 pbuffer config, ES 3 context (ES 2 if refused), 16x16 pbuffer.
    const int config_attributes[] = {0x3033, 0x0001, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038};
    void *config = nullptr;
    int count = 0;
    eglChooseConfig(display, config_attributes, &config, 1, &count);
    const int es3[] = {0x3098, 3, 0x3038}, es2[] = {0x3098, 2, 0x3038};
    void *gl = count ? eglCreateContext(display, config, nullptr, es3) : nullptr;
    if (count && !gl) gl = eglCreateContext(display, config, nullptr, es2);
    step("eglCreateContext", gl ? S_OK : E_FAIL);
    const int pbuffer_attributes[] = {0x3057, 16, 0x3056, 16, 0x3038};
    void *surface = gl ? eglCreatePbufferSurface(display, config, pbuffer_attributes) : nullptr;
    step("eglCreatePbufferSurface", surface ? S_OK : E_FAIL);
    if (surface && step("eglMakeCurrent", eglMakeCurrent(display, surface, surface, gl) ? S_OK : E_FAIL)) {
        const auto glGetString = reinterpret_cast<get_string>(reinterpret_cast<void *>(GetProcAddress(gles, "glGetString")));
        const auto glClearColor = reinterpret_cast<clear_color>(reinterpret_cast<void *>(GetProcAddress(gles, "glClearColor")));
        const auto glClear = reinterpret_cast<clear>(reinterpret_cast<void *>(GetProcAddress(gles, "glClear")));
        const auto glFinish = reinterpret_cast<finish>(reinterpret_cast<void *>(GetProcAddress(gles, "glFinish")));
        if (glGetString && glClearColor && glClear && glFinish) {
            printf("step angle renderer=%s\n", reinterpret_cast<const char *>(glGetString(0x1F01)));
            glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
            glClear(0x4000);
            glFinish();
            step("glClear.glFinish", S_OK);
        }
    }
    step("DCompositionCreateDevice3", dcomp("DCompositionCreateDevice3", dxgi, iid_dcomp_desktop_device));
    step("GetDeviceRemovedReason.last", S_OK);
    return failures ? 1 : 0;
}

// ProcessSignaturePolicy with MicrosoftSignedOnly, as the GPU process sandbox sets it.
HRESULT signed_only()
{
    typedef BOOL (WINAPI *set_policy)(int, void *, SIZE_T);
    const auto set = reinterpret_cast<set_policy>(reinterpret_cast<void *>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessMitigationPolicy")));
    if (!set) return HRESULT_FROM_WIN32(GetLastError());
    DWORD policy = 1; // MicrosoftSignedOnly
    return set(8 /* ProcessSignaturePolicy */, &policy, sizeof(policy)) ? S_OK :
        HRESULT_FROM_WIN32(GetLastError());
}

void shaders(bool restrict_images)
{
    static const char vertex[] =
        "float4 main(float4 p : POSITION) : SV_Position { return p; }";
    static const char pixel[] =
        "float4 main() : SV_Target { return float4(0.25, 0.5, 0.75, 1.0); }";
    // Compiled first: d3dcompiler_47.dll is loaded before the policy is on.
    ID3DBlob *vertex_code = nullptr, *pixel_code = nullptr;
    HRESULT hr = D3DCompile(vertex, sizeof(vertex) - 1, nullptr, nullptr, nullptr, "main",
        "vs_4_0", 0, 0, &vertex_code, nullptr);
    if (SUCCEEDED(hr))
        hr = D3DCompile(pixel, sizeof(pixel) - 1, nullptr, nullptr, nullptr, "main",
            "ps_4_0", 0, 0, &pixel_code, nullptr);
    if (!step("D3DCompile", hr)) return;
    if (restrict_images && !step("SetProcessMitigationPolicy.MicrosoftSignedOnly", signed_only()))
        return;
    ID3D11VertexShader *vertex_shader = nullptr;
    ID3D11PixelShader *pixel_shader = nullptr;
    step("CreateVertexShader", device->CreateVertexShader(vertex_code->GetBufferPointer(),
        vertex_code->GetBufferSize(), nullptr, &vertex_shader));
    step("CreatePixelShader", device->CreatePixelShader(pixel_code->GetBufferPointer(),
        pixel_code->GetBufferSize(), nullptr, &pixel_shader));
    context->Flush();
    step("Flush.after_shaders", S_OK);
}

int run_case(const char *name, UINT flags)
{
    case_name = name;
    if (!strcmp(name, "angle")) return angle_case();
    // "<case>-low" is <case> in a low integrity child; the parent lowers it.
    char plain[32];
    snprintf(plain, sizeof(plain), "%s", name);
    const size_t length = strlen(plain);
    if (length > 4 && !strcmp(plain + length - 4, "-low")) plain[length - 4] = 0;
    name = plain;
    const bool warp = !strcmp(name, "dcomp3-warp");
    HRESULT hr = create_device(warp ? PROBE_WARP : PROBE_OURS, flags);
    printf("step %s D3D11CreateDevice hr=0x%08lx flags=0x%x level=0x%x\n", case_name,
        static_cast<unsigned long>(hr), flags, device ? device->GetFeatureLevel() : 0);
    if (FAILED(hr)) return 2;
    step("GetDeviceRemovedReason.first", S_OK);

    IDXGIDevice *dxgi = nullptr;
    if (!step("QI.IDXGIDevice", device->QueryInterface(__uuidof(IDXGIDevice),
            reinterpret_cast<void **>(&dxgi)))) return 1;

    if (!strcmp(name, "dcomp-null"))
        step("DCompositionCreateDevice3.null", dcomp("DCompositionCreateDevice3", nullptr, iid_dcomp_desktop_device));
    else if (!strcmp(name, "dcomp1"))
        step("DCompositionCreateDevice", dcomp("DCompositionCreateDevice", dxgi, iid_dcomp_device));
    else if (!strcmp(name, "dcomp2"))
        step("DCompositionCreateDevice2", dcomp("DCompositionCreateDevice2", dxgi, iid_dcomp_desktop_device));
    else if (!strcmp(name, "dcomp3") || warp)
        step("DCompositionCreateDevice3", dcomp("DCompositionCreateDevice3", dxgi, iid_dcomp_desktop_device));
    else if (!strcmp(name, "dcomp3-d3d"))
        step("DCompositionCreateDevice3.d3d", dcomp("DCompositionCreateDevice3", device, iid_dcomp_device));
    else if (!strcmp(name, "pieces"))
        pieces();
    else if (!strcmp(name, "shader") || !strcmp(name, "shader-msonly")) {
        shaders(!strcmp(name, "shader-msonly"));
        step("DCompositionCreateDevice3", dcomp("DCompositionCreateDevice3", dxgi, iid_dcomp_desktop_device));
    }
    else if (strcmp(name, "device"))
        return 2;

    context->Flush();
    step("GetDeviceRemovedReason.last", S_OK);
    // No release: Edge's GPU process keeps both devices.
    return failures ? 1 : 0;
}

void print_trace(const char *name, DWORD pid)
{
    char exe[MAX_PATH] = "";
    char path[MAX_PATH * 2];
    const DWORD got = GetModuleFileNameA(nullptr, exe, sizeof(exe) - 1);
    const char *base = got ? strrchr(exe, '\\') : nullptr;
    snprintf(path, sizeof(path), "C:\\ProgramData\\osvgpu\\trace\\%s-%lu.log",
        base ? base + 1 : "unknown", pid);
    FILE *file = fopen(path, "rb");
    if (!file) return;
    char line[512];
    unsigned lines = 0, total = 0;
    while (fgets(line, sizeof(line), file)) ++total;
    rewind(file);
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        if (++lines + 150 > total || strstr(line, "SetErrorCb") || strstr(line, "rejected") ||
            strstr(line, "refused") || strstr(line, "failed"))
            printf("trace %s %u %s\n", name, lines, line);
    }
    printf("trace %s lines=%u\n", name, lines);
    fclose(file);
}

// A copy of this process's token at low integrity, or null.
HANDLE low_token()
{
    HANDLE own = nullptr, copy = nullptr;
    PSID sid = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY |
            TOKEN_ADJUST_DEFAULT | TOKEN_ASSIGN_PRIMARY, &own)) return nullptr;
    const BOOL copied = DuplicateTokenEx(own, 0, nullptr, SecurityImpersonation, TokenPrimary, &copy);
    CloseHandle(own);
    if (!copied) return nullptr;
    if (!ConvertStringSidToSidA("S-1-16-4096", &sid)) {
        CloseHandle(copy);
        return nullptr;
    }
    TOKEN_MANDATORY_LABEL label = {};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    label.Label.Sid = sid;
    const BOOL set = SetTokenInformation(copy, TokenIntegrityLevel, &label,
        sizeof(label) + GetLengthSid(sid));
    LocalFree(sid);
    if (!set) {
        CloseHandle(copy);
        return nullptr;
    }
    return copy;
}

// Runs one case in a child and returns its exit code, or 2.
int child(const char *name, const char *flags)
{
    char exe[MAX_PATH] = "";
    char command[MAX_PATH * 2];
    if (!GetModuleFileNameA(nullptr, exe, sizeof(exe) - 1)) return 2;
    snprintf(command, sizeof(command), "\"%s\" --case %s --flags %s", exe, name, flags);
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    BOOL started;
    fflush(stdout);
    const size_t length = strlen(name);
    if (length > 4 && !strcmp(name + length - 4, "-low")) {
        HANDLE token = low_token();
        if (!token) {
            printf("case %s flags=%s not run: low token error=%lu\n", name, flags, GetLastError());
            return 2;
        }
        started = CreateProcessAsUserA(token, nullptr, command, nullptr, nullptr, TRUE, 0,
            nullptr, nullptr, &startup, &process);
        CloseHandle(token);
    } else {
        started = CreateProcessA(nullptr, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr,
            &startup, &process);
    }
    if (!started) {
        printf("case %s flags=%s not run: create process error=%lu\n", name, flags, GetLastError());
        return 2;
    }
    DWORD code = 2;
    if (WaitForSingleObject(process.hProcess, 60000) != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 2);
        WaitForSingleObject(process.hProcess, 5000);
        printf("case %s flags=%s timed out\n", name, flags);
    }
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    print_trace(name, process.dwProcessId);
    printf("case %s flags=%s exit=%lu %s\n", name, flags, code, code == 0 ? "PASS" : "FAIL");
    fflush(stdout);
    return static_cast<int>(code);
}

} // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 5 && !strcmp(argv[1], "--case") && !strcmp(argv[3], "--flags")) {
        const UINT flags = !strcmp(argv[4], "bgra") ? D3D11_CREATE_DEVICE_BGRA_SUPPORT : 0;
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        // The parent prints the verdict; a child ends without unloading anything.
        const int code = run_case(argv[2], flags);
        fflush(stdout);
        ExitProcess(code);
    }
    if (argc != 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        probe_result(stdout, "dcomp device", false);
        return probe_finish(stdout, 2);
    }

    CreateDirectoryA("C:\\ProgramData\\osvgpu", nullptr);
    CreateDirectoryA("C:\\ProgramData\\osvgpu\\trace", nullptr);
    {
        // Low integrity processes may write in the trace folder.
        PSECURITY_DESCRIPTOR label = nullptr;
        BOOL labelled = ConvertStringSecurityDescriptorToSecurityDescriptorA(
            "S:(ML;OICI;NW;;;LW)", SDDL_REVISION_1, &label, nullptr);
        if (labelled)
            labelled = SetFileSecurityA("C:\\ProgramData\\osvgpu\\trace", LABEL_SECURITY_INFORMATION, label);
        printf("trace folder low label=%d error=%lu\n", labelled, labelled ? 0 : GetLastError());
        if (label) LocalFree(label);
    }
    static const char *const both[] = {
        "device", "dcomp-null", "dcomp1", "dcomp2", "dcomp3", "dcomp3-d3d", "pieces",
    };
    unsigned cases = 0, failed = 0;
    bool setup = false;
    auto run = [&](const char *name, const char *flags, bool judged) {
        const int code = child(name, flags);
        if (!judged) return;
        ++cases;
        if (code != 0) ++failed;
        if (code != 0 && code != 1) setup = true;
    };
    for (const char *flags : {"0", "bgra"})
        for (const char *name : both) run(name, flags, true);
    run("angle", "0", false);
    run("shader", "0", true);
    run("shader-msonly", "0", true);
    run("device-low", "0", true);
    run("dcomp3-low", "0", true);
    run("shader-low", "0", true);
    run("dcomp3-warp", "0", false);

    printf("SUMMARY cases=%u failures=%u\n", cases, failed);
    probe_result(stdout, "dcomp device", failed == 0);
    return probe_finish(stdout, failed == 0 ? 0 : setup ? 2 : 1);
}
