// SPDX-License-Identifier: MIT
//
// A shared D3D11 texture between two processes on the OSVGPU adapter, the way
// DWM receives window content: exact pixels both ways, and the cost of the
// open and of the first use.
//
// Usage: test_d3d11_shared_cost legacy|keyed|nt WIDTH HEIGHT OPENS
//   legacy  D3D11_RESOURCE_MISC_SHARED and a legacy shared handle
//   keyed   legacy handle with a keyed mutex
//   nt      NT handle (opened by name) with a keyed mutex
//
// The producer fills the surface with colour A. The consumer opens it OPENS
// times; each time it samples the surface in a draw into its own target and
// checks every pixel, as a compositor would. The consumer then clears the
// shared surface to colour B, and the producer checks every pixel of its own
// resource. Neither process copies the surface to the other, so B can only
// reach the producer through one shared backing.
#include <windows.h>
#include <wrl/client.h>
#include "d3d11_resource_probe.hpp"
#include <string>
#include <vector>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

namespace {

constexpr UINT kMaxOpens = 200;
constexpr DWORD kTimeout = 20000;
/* BGRA byte order, as stored. */
constexpr UINT kColourA = 0xff2f6195u, kColourB = 0xffc87b21u;

bool check(const char *operation, HRESULT status)
{
    if (status != S_OK)
        printf("%s hr=0x%08lx\n", operation, static_cast<unsigned long>(status));
    return status == S_OK;
}

double elapsed_us(const LARGE_INTEGER &from, const LARGE_INTEGER &to)
{
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    return (to.QuadPart - from.QuadPart) * 1e6 / frequency.QuadPart;
}

int compare_double(const void *left, const void *right)
{
    const double a = *static_cast<const double *>(left), b = *static_cast<const double *>(right);
    return (a > b) - (a < b);
}

void report(const char *label, double *samples, UINT count)
{
    const double first = samples[0];
    qsort(samples, count, sizeof(samples[0]), compare_double);
    printf("%s FirstUs=%.1f MedianUs=%.1f MaxUs=%.1f Samples=%u\n", label, first,
        samples[count / 2], samples[count - 1], count);
}

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11Query *event = nullptr;

    bool create(probe_adapter adapter)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
        resource_check(probe_d3d11_create(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1,
            &device, &context), "device creation");
        const D3D11_QUERY_DESC query = {D3D11_QUERY_EVENT, 0};
        return check("CreateQuery", device->CreateQuery(&query, &event));
    }

    bool wait_idle()
    {
        context->End(event);
        context->Flush();
        const ULONGLONG deadline = GetTickCount64() + kTimeout;
        BOOL done = FALSE;
        for (;;) {
            const HRESULT status = context->GetData(event, &done, sizeof(done), 0);
            if (status == S_OK && done) return true;
            if (FAILED(status)) return check("GetData", status);
            if (GetTickCount64() > deadline) {
                printf("Event query timed out\n");
                return false;
            }
            SwitchToThread();
        }
    }

    bool clear(ID3D11Texture2D *texture, UINT bgra)
    {
        ID3D11RenderTargetView *view = nullptr;
        if (!check("CreateRTV", device->CreateRenderTargetView(texture, nullptr, &view)))
            return false;
        const FLOAT colour[4] = {((bgra >> 16) & 255) / 255.f, ((bgra >> 8) & 255) / 255.f,
            (bgra & 255) / 255.f, ((bgra >> 24) & 255) / 255.f};
        context->ClearRenderTargetView(view, colour);
        view->Release();
        return wait_idle() && check("DeviceStatus", device->GetDeviceRemovedReason());
    }

    bool exact(ID3D11Texture2D *texture, UINT expected, const char *label)
    {
        D3D11_TEXTURE2D_DESC desc = {};
        texture->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.BindFlags = desc.MiscFlags = 0;
        ID3D11Texture2D *staging = nullptr;
        if (!check("CreateStaging", device->CreateTexture2D(&desc, nullptr, &staging)))
            return false;
        context->CopyResource(staging, texture);
        D3D11_MAPPED_SUBRESOURCE map = {};
        const bool mapped = check("Map", context->Map(staging, 0, D3D11_MAP_READ, 0, &map));
        UINT wrong = 0, first = 0;
        if (mapped) {
            for (UINT y = 0; y < desc.Height; ++y) {
                const UINT *row = reinterpret_cast<const UINT *>(
                    static_cast<const BYTE *>(map.pData) + static_cast<SIZE_T>(y) * map.RowPitch);
                for (UINT x = 0; x < desc.Width; ++x)
                    if (row[x] != expected && !wrong++) first = row[x];
            }
            context->Unmap(staging, 0);
        }
        staging->Release();
        if (!mapped || wrong) {
            printf("%s wrong=%u first=0x%08x expected=0x%08x\n", label, wrong, first, expected);
            return false;
        }
        return true;
    }
};

/* A full-screen draw that loads each texel of the shared surface. */
struct sampler_pass {
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11Texture2D *target = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;

    bool create(gpu &g, UINT width, UINT height)
    {
        HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr,
            LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!compiler) return false;
        decltype(&D3DCompile) compile = nullptr;
        FARPROC entry = GetProcAddress(compiler, "D3DCompile");
        memcpy(&compile, &entry, sizeof(compile));
        const char source[] =
            "Texture2D t:register(t0);"
            "float4 vs(uint i:SV_VertexID):SV_Position{"
            "return float4(i==2?3:-1,i==1?3:-1,0,1);}"
            "float4 ps(float4 p:SV_Position):SV_Target{return t.Load(int3(p.xy,0));}";
        ID3DBlob *v = nullptr, *p = nullptr;
        bool ok = compile &&
            check("CompileVS", compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr,
                "vs", "vs_4_0", 0, 0, &v, nullptr)) &&
            check("CompilePS", compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr,
                "ps", "ps_4_0", 0, 0, &p, nullptr)) &&
            check("CreateVS", g.device->CreateVertexShader(v->GetBufferPointer(),
                v->GetBufferSize(), nullptr, &vs)) &&
            check("CreatePS", g.device->CreatePixelShader(p->GetBufferPointer(),
                p->GetBufferSize(), nullptr, &ps));
        if (v) v->Release();
        if (p) p->Release();
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        return ok && check("CreateTarget", g.device->CreateTexture2D(&desc, nullptr, &target)) &&
            check("CreateTargetRTV", g.device->CreateRenderTargetView(target, nullptr, &rtv));
    }

    bool draw(gpu &g, ID3D11Texture2D *source)
    {
        ID3D11ShaderResourceView *view = nullptr;
        if (!check("CreateSRV", g.device->CreateShaderResourceView(source, nullptr, &view)))
            return false;
        D3D11_TEXTURE2D_DESC desc = {};
        target->GetDesc(&desc);
        const FLOAT black[4] = {0, 0, 0, 0};
        g.context->OMSetRenderTargets(1, &rtv, nullptr);
        g.context->ClearRenderTargetView(rtv, black);
        const D3D11_VIEWPORT viewport = {0, 0, static_cast<FLOAT>(desc.Width),
            static_cast<FLOAT>(desc.Height), 0, 1};
        g.context->RSSetViewports(1, &viewport);
        g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g.context->VSSetShader(vs, nullptr, 0);
        g.context->PSSetShader(ps, nullptr, 0);
        g.context->PSSetShaderResources(0, 1, &view);
        g.context->Draw(3, 0);
        ID3D11ShaderResourceView *none = nullptr;
        g.context->PSSetShaderResources(0, 1, &none);
        view->Release();
        return g.wait_idle() && check("DrawDeviceStatus", g.device->GetDeviceRemovedReason());
    }
};

struct kind {
    bool keyed, nt, inherited, fp16;
};

bool acquire(IDXGIKeyedMutex *mutex, UINT64 key)
{
    return !mutex || check("AcquireSync", mutex->AcquireSync(key, kTimeout));
}

bool release(IDXGIKeyedMutex *mutex, UINT64 key)
{
    return !mutex || check("ReleaseSync", mutex->ReleaseSync(key));
}

int consume(const kind &k, const wchar_t *handle_text, const wchar_t *ready_name,
    const wchar_t *done_name, UINT width, UINT height, UINT opens, probe_adapter adapter)
{
    gpu g;
    sampler_pass pass;
    if (!g.create(adapter) || !pass.create(g, width, height)) return 1;
    HANDLE ready = OpenEventW(SYNCHRONIZE, FALSE, ready_name);
    HANDLE done = OpenEventW(EVENT_MODIFY_STATE, FALSE, done_name);
    if (!ready || !done || WaitForSingleObject(ready, kTimeout) != WAIT_OBJECT_0) {
        printf("Consumer handshake failed\n");
        return 1;
    }
    static double open_us[kMaxOpens], use_us[kMaxOpens];
    ID3D11Texture2D *shared = nullptr;
    for (UINT i = 0; i < opens; ++i) {
        if (shared) shared->Release();
        shared = nullptr;
        LARGE_INTEGER start, opened, used;
        QueryPerformanceCounter(&start);
        HRESULT status;
        if (k.nt) {
            ID3D11Device1 *device1 = nullptr;
            status = g.device->QueryInterface(__uuidof(ID3D11Device1),
                reinterpret_cast<void **>(&device1));
            if (SUCCEEDED(status)) {
                if (k.inherited) {
                    const HANDLE handle = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(
                        wcstoull(handle_text, nullptr, 16)));
                    status = device1->OpenSharedResource1(handle, __uuidof(ID3D11Texture2D),
                        reinterpret_cast<void **>(&shared));
                } else status = device1->OpenSharedResourceByName(handle_text,
                    DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                    __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&shared));
                device1->Release();
            }
        } else {
            const HANDLE handle = reinterpret_cast<HANDLE>(
                static_cast<ULONG_PTR>(wcstoull(handle_text, nullptr, 16)));
            status = g.device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D),
                reinterpret_cast<void **>(&shared));
        }
        QueryPerformanceCounter(&opened);
        if (!check("OpenSharedResource", status)) return 1;
        IDXGIKeyedMutex *mutex = nullptr;
        if (k.keyed && !check("ConsumerKeyedMutex", shared->QueryInterface(
                __uuidof(IDXGIKeyedMutex), reinterpret_cast<void **>(&mutex))))
            return 1;
        /* Key 1 belongs to the consumer after the producer's first release. */
        if (!acquire(mutex, 1) || !pass.draw(g, shared)) return 1;
        QueryPerformanceCounter(&used);
        open_us[i] = elapsed_us(start, opened);
        use_us[i] = elapsed_us(opened, used);
        if (!g.exact(pass.target, kColourA, "ConsumerSampledPixels")) return 1;
        const bool last = i + 1 == opens;
        if (last && !k.inherited && !g.clear(shared, kColourB)) return 1;
        if (!release(mutex, last ? 0 : 1)) return 1;
        if (mutex) mutex->Release();
    }
    printf("ConsumerSampledExact=%ux%u opens=%u\n", width, height, opens);
    report("Open", open_us, opens);
    report("FirstUse", use_us, opens);
    SetEvent(done);
    if (shared) shared->Release();
    return 0;
}

// The encoder opens a READ handle on its own D3D11 device in the same process.
bool read_peer(HANDLE handle, UINT width, UINT height, probe_adapter adapter)
{
    using Microsoft::WRL::ComPtr;
    gpu peer;
    sampler_pass pass;
    if (!peer.create(adapter) || !pass.create(peer, width, height)) return false;
    ComPtr<ID3D11Device1> device;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    if (!check("PeerDevice1", peer.device->QueryInterface(IID_PPV_ARGS(&device))) ||
        !check("PeerOpenSharedResource1", device->OpenSharedResource1(handle, IID_PPV_ARGS(&texture))) ||
        !check("PeerKeyedMutex", texture.As(&mutex)) || !acquire(mutex.Get(), 1)) return false;
    const bool exact = pass.draw(peer, texture.Get()) && peer.exact(pass.target, kColourA, "PeerPixels");
    return release(mutex.Get(), 1) && exact;
}

int produce(const kind &k, const wchar_t *kind_text, UINT width, UINT height, UINT opens, probe_adapter adapter)
{
    gpu g;
    if (!g.create(adapter)) return 1;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = k.fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = k.nt ? D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
        D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX :
        k.keyed ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : D3D11_RESOURCE_MISC_SHARED;
    ID3D11Texture2D *texture = nullptr;
    LARGE_INTEGER start, created;
    QueryPerformanceCounter(&start);
    if (!check("CreateSharedTexture", g.device->CreateTexture2D(&desc, nullptr, &texture)))
        return 1;
    QueryPerformanceCounter(&created);
    printf("CreateUs=%.1f\n", elapsed_us(start, created));
    IDXGIKeyedMutex *mutex = nullptr;
    if (k.keyed && !check("ProducerKeyedMutex", texture->QueryInterface(
            __uuidof(IDXGIKeyedMutex), reinterpret_cast<void **>(&mutex))))
        return 1;
    wchar_t handle_text[96], ready_name[96], done_name[96];
    swprintf(ready_name, 96, L"Local\\osvgpu-shared-ready-%lu", GetCurrentProcessId());
    swprintf(done_name, 96, L"Local\\osvgpu-shared-done-%lu", GetCurrentProcessId());
    HANDLE nt_handle = nullptr;
    if (k.nt) {
        swprintf(handle_text, 96, L"Local\\osvgpu-shared-nt-%lu", GetCurrentProcessId());
        IDXGIResource1 *resource = nullptr;
        if (!check("QueryResource1", texture->QueryInterface(__uuidof(IDXGIResource1),
                reinterpret_cast<void **>(&resource))))
            return 1;
        SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
        const HRESULT status = resource->CreateSharedHandle(k.inherited ? &inherit : nullptr,
            k.inherited ? DXGI_SHARED_RESOURCE_READ : DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
            k.inherited ? nullptr : handle_text, &nt_handle);
        resource->Release();
        if (!check("CreateSharedHandle", status)) return 1;
        if (k.inherited) swprintf(handle_text, 96, L"%llx",
            static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(nt_handle)));
    } else {
        IDXGIResource *resource = nullptr;
        HANDLE handle = nullptr;
        if (!check("QueryResource", texture->QueryInterface(__uuidof(IDXGIResource),
                reinterpret_cast<void **>(&resource))))
            return 1;
        const HRESULT status = resource->GetSharedHandle(&handle);
        resource->Release();
        if (!check("GetSharedHandle", status)) return 1;
        swprintf(handle_text, 96, L"%llx",
            static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(handle)));
    }
    if (!acquire(mutex, 0) || !g.clear(texture, kColourA) || !release(mutex, 1)) return 1;
    if (k.inherited && !read_peer(nt_handle, width, height, adapter)) return 1;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, done_name);
    if (!ready || !done) return 1;
    wchar_t self[MAX_PATH], command[1024];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    swprintf(command, 1024, L"\"%ls\" consume %ls %u %u %u %ls %ls %ls%ls", self, kind_text,
        width, height, opens, handle_text, ready_name, done_name,
        adapter == PROBE_WARP ? L" --reference warp" :
        adapter == PROBE_BASIC_RENDER ? L" --reference basic-render" : L"");
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION child = {};
    if (!CreateProcessW(self, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
            &child)) {
        printf("CreateProcess failed %lu\n", GetLastError());
        return 1;
    }
    SetEvent(ready);
    const bool exited = WaitForSingleObject(child.hProcess, 4 * kTimeout) == WAIT_OBJECT_0;
    DWORD code = 1;
    if (!exited) TerminateProcess(child.hProcess, 1);
    else GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    if (!exited || code || WaitForSingleObject(done, 0) != WAIT_OBJECT_0) {
        printf("Consumer failed exit=%lu exited=%u\n", code, exited);
        return 1;
    }
    if (!acquire(mutex, 0) || (!k.inherited && !g.exact(texture, kColourB, "ProducerPixelsAfterConsumerWrite")) ||
        !release(mutex, 0))
        return 1;
    puts(k.inherited ? "RESULT shared peer-and-child pixels=exact" : "ProducerSeesConsumerWrite=exact");
    if (mutex) mutex->Release();
    texture->Release();
    if (nt_handle) CloseHandle(nt_handle);
    return 0;
}

bool parse_kind(const wchar_t *text, kind &k)
{
    k.fp16 = !wcscmp(text, L"nt-handle-fp16");
    k.inherited = k.fp16 || !wcscmp(text, L"nt-handle");
    k.nt = k.inherited || !wcscmp(text, L"nt");
    k.keyed = k.nt || !wcscmp(text, L"keyed");
    return k.keyed || !wcscmp(text, L"legacy");
}

} // namespace

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<std::string> utf8(argc);
    std::vector<char *> narrow(argc);
    std::vector<const wchar_t *> positional;
    for (int i = 0; i < argc; ++i) {
        const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
            nullptr, 0, nullptr, nullptr);
        if (!size) return resource_result("arguments", 2);
        utf8[i].resize(size);
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
            utf8[i].data(), size, nullptr, nullptr))
            return resource_result("arguments", 2);
        narrow[i] = utf8[i].data();
    }
    probe_options options;
    if (!resource_parse(argc, narrow.data(), options, [&](int, char *const *args) {
        if (args[0][0] == '-') return 0;
        positional.push_back(argv[args - narrow.data()]);
        return 1;
    })) return resource_result("arguments", 2);
    kind k = {};
    const bool consumer = positional.size() == 8 && !wcscmp(positional[0], L"consume");
    if (!consumer && positional.size() != 4) return resource_result("arguments", 2);
    const int base = consumer ? 1 : 0;
    if (!parse_kind(positional[base], k)) return resource_result("arguments", 2);
    UINT values[3];
    for (int i = 0; i < 3; ++i) {
        const wchar_t *arg = positional[base + 1 + i];
        wchar_t *end;
        errno = 0;
        values[i] = wcstoul(arg, &end, 10);
        if (*arg < L'0' || *arg > L'9' || *end || errno == ERANGE)
            return resource_result("arguments", 2);
    }
    const UINT width = values[0], height = values[1], opens = values[2];
    if (!width || width > 4096 || !height || height > 4096 || !opens || opens > kMaxOpens)
        return resource_result("arguments", 2);
    if (resource_wine_reference(options.adapter)) return resource_result("device creation", 2);
    if (consumer)
        return resource_result("shared cost consumer", consume(k, positional[5], positional[6],
            positional[7], width, height, opens, options.adapter));
    printf("Config kind=%ls size=%ux%u opens=%u\n", positional[0], width, height, opens);
    const int result = produce(k, positional[0], width, height, opens, options.adapter);
    printf(result ? "FAIL\n" : "PASS\n");
    return resource_result("shared cost", result);
}
