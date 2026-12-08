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
// and, with flags 0 only:
//   dcomp3-low    dcomp3 in a low integrity child (the GPU process sandbox
//                 lowers its integrity level)
//   dcomp3-warp   dcomp3 on WARP, for comparison only
//
// A trace build of the driver without an ETW session writes its DDI trace to
// C:\ProgramData\osvgpu\trace\<exe>-<pid>.log when that folder exists. The
// parent makes the folder and prints each child's file (up to 400 lines, and
// after that only the SetErrorCb and rejected lines) as "trace <case> <line>".
// A low integrity child cannot write there, so it has no trace lines.
//
// Usage: test_d3d11_dcomp_device [--case <name> --flags <0|bgra>]
// Exit 0: every judged step passed. 1: a step failed. 2: setup failure.
#include <windows.h>
#include <d3d11_1.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <sddl.h>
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

int run_case(const char *name, UINT flags)
{
    case_name = name;
    const bool warp = !strcmp(name, "dcomp3-warp");
    HRESULT hr = create_device(warp ? PROBE_WARP : PROBE_OURS, flags);
    printf("step %s D3D11CreateDevice hr=0x%08lx flags=0x%x level=0x%x\n", name,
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
    else if (!strcmp(name, "dcomp3") || !strcmp(name, "dcomp3-low") || warp)
        step("DCompositionCreateDevice3", dcomp("DCompositionCreateDevice3", dxgi, iid_dcomp_desktop_device));
    else if (!strcmp(name, "dcomp3-d3d"))
        step("DCompositionCreateDevice3.d3d", dcomp("DCompositionCreateDevice3", device, iid_dcomp_device));
    else if (!strcmp(name, "pieces"))
        pieces();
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
    unsigned lines = 0;
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        if (++lines <= 400 || strstr(line, "SetErrorCb") || strstr(line, "rejected"))
            printf("trace %s %s\n", name, line);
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
    if (!strcmp(name, "dcomp3-low")) {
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
    run("dcomp3-low", "0", true);
    run("dcomp3-warp", "0", false);

    printf("SUMMARY cases=%u failures=%u\n", cases, failed);
    probe_result(stdout, "dcomp device", failed == 0);
    return probe_finish(stdout, failed == 0 ? 0 : setup ? 2 : 1);
}
