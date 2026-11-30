// SPDX-License-Identifier: MIT
// Cost of the upload and CPU-mapping paths Direct2D uses for glyph atlases and
// bitmaps: Map of staging textures, copies from staging and UpdateSubresource.
// Each probe times one call while queued GPU work is still running, and checks
// that the bytes arrive and that GPU work queued before an upload still sees the
// old texels.
//
// Usage: test_d3d11_upload_cost [--rounds N] [--require-no-wait] [--warp]
//        [--opened | --opened-keyed | --opened-nt | --cross-process]
// --opened makes the sampled atlas a shared texture that a second device creates
// and this one opens. After each "sampled" probe the creating device reads it
// back too. A driver may make these probes wait.
// --opened-keyed shares it with a keyed mutex, which this device holds while it
// uses the atlas. --opened-nt shares it with an NT handle (and a keyed mutex)
// and opens it with OpenSharedResource1. --cross-process shares it from this
// process and runs the probes in a second one (it starts itself with
// --open-handle), then reads the final contents back on the creating device.
// --bgra runs with B8G8R8A8_UNORM textures from feature level 10_1 devices and
// binds shares as render targets too: the descriptor of test_d3d11_shared_cost.
// --share-matrix only asks CreateTexture2D for each combination of feature
// level, format, bind flags and kind of share, and prints each answer.
// Exit 4: making or opening that kind of share failed (the call and its result
// are printed).
//
// "write" probes only hand data to the GPU; a driver need not wait in them.
// "gpu-order" probes must either wait or keep the old bytes visible to earlier
// work. "readback" probes read GPU-written data and have to wait (controls).
// Exit 0: every byte correct (and, with --require-no-wait, no "write" probe
// waited). Exit 1: wrong bytes. Exit 3: a "write" probe waited, or its load was
// too short to tell. Exit 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

static const UINT ATLAS = 256, PATCH = 64, LOAD_SIZE = 2048, MAX_ROUNDS = 9;
/* --bgra changes both. */
static DXGI_FORMAT texture_format = DXGI_FORMAT_R8G8B8A8_UNORM;
static D3D_FEATURE_LEVEL wanted_level = D3D_FEATURE_LEVEL_10_0;

static const char shader[] = R"(
Texture2D atlas : register(t0);
SamplerState point_sampler : register(s0);
float4 vs(float2 p : POSITION) : SV_Position { return float4(p, 0, 1); }
// The load adds almost nothing per instance but reads the atlas every pixel.
float4 load(float4 p : SV_Position) : SV_Target
{
    return atlas.Sample(point_sampler, float2(0.5 / 256.0, 0.5 / 256.0)) / 255.0;
}
float4 witness(float4 p : SV_Position) : SV_Target
{
    return atlas.Sample(point_sampler, float2(0.5 / 256.0, 0.5 / 256.0));
}
)";

static ID3D11Device *device;
static ID3D11DeviceContext *context;
static ID3D11Query *query;
static unsigned wrong_total;

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::printf("%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        std::exit(2);
    }
}

static double now_ms()
{
    static LARGE_INTEGER frequency;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart * 1e3 / frequency.QuadPart;
}

static void wait_idle()
{
    context->End(query);
    context->Flush();
    BOOL done = FALSE;
    HRESULT hr;
    while ((hr = context->GetData(query, &done, sizeof(done), 0)) == S_FALSE) Sleep(0);
    check(hr, "GetData");
}

static ID3D11Texture2D *texture(UINT width, UINT height, D3D11_USAGE usage, UINT bind, UINT access)
{
    const D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, texture_format, {1, 0},
        usage, bind, access, 0};
    ID3D11Texture2D *result = nullptr;
    check(device->CreateTexture2D(&desc, nullptr, &result), "CreateTexture2D");
    return result;
}

// Neighbouring texels, rounds and probes all differ, so stale or misplaced
// bytes cannot pass.
static UINT32 texel(UINT seed, UINT x, UINT y)
{
    return 0xff000000u | ((seed * 29u + x) & 0xffu) | (((seed * 7u + y) & 0xffu) << 8) |
        (((seed * 3u + x + 5u * y) & 0xffu) << 16);
}

static std::vector<UINT32> pattern(UINT seed)
{
    std::vector<UINT32> bytes(PATCH * PATCH);
    for (UINT y = 0; y < PATCH; ++y)
        for (UINT x = 0; x < PATCH; ++x) bytes[y * PATCH + x] = texel(seed, x, y);
    return bytes;
}

static void write_rows(const D3D11_MAPPED_SUBRESOURCE &mapped, const std::vector<UINT32> &bytes)
{
    for (UINT y = 0; y < PATCH; ++y)
        std::memcpy(static_cast<char *>(mapped.pData) + y * mapped.RowPitch, &bytes[y * PATCH],
            PATCH * 4);
}

static ID3D11Texture2D *readback_patch, *readback_pixel;

static unsigned compare_staging(ID3D11Texture2D *staging, UINT seed, const char *what)
{
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapReadback");
    unsigned wrong = 0;
    for (UINT y = 0; y < PATCH; ++y)
        for (UINT x = 0; x < PATCH; ++x) {
            UINT32 actual;
            std::memcpy(&actual, static_cast<char *>(mapped.pData) + y * mapped.RowPitch + x * 4, 4);
            if (actual != texel(seed, x, y)) {
                if (!wrong)
                    std::printf("first_wrong what=%s x=%u y=%u got=%08x want=%08x\n", what, x, y,
                        actual, texel(seed, x, y));
                ++wrong;
            }
        }
    context->Unmap(staging, 0);
    return wrong;
}

// With --opened: the device that created the shared atlas.
static ID3D11Device *creator;
static ID3D11DeviceContext *creator_context;
static ID3D11Texture2D *created, *creator_readback;
static IDXGIKeyedMutex *creator_mutex, *device_mutex;

enum Share { SHARE_LEGACY, SHARE_KEYED, SHARE_NT };

// A share the runtime or the driver does not make is a result, not a failure.
static void check_share(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::printf("share refused: %s=0x%08lx\n", operation, static_cast<unsigned long>(hr));
        std::exit(4);
    }
}

static void keyed(IDXGIKeyedMutex *mutex, bool acquire)
{
    if (!mutex) return;
    if (acquire) {
        const HRESULT hr = mutex->AcquireSync(0, 5000);
        if (hr != S_OK) {
            std::printf("AcquireSync=0x%08lx\n", static_cast<unsigned long>(hr));
            std::exit(2);
        }
    } else {
        check(mutex->ReleaseSync(0), "ReleaseSync");
    }
}

// A second device creates the atlas as a shared texture. *handle receives its
// shared handle.
static void create_shared_atlas(IDXGIAdapter *adapter, D3D_DRIVER_TYPE type, Share share,
    HANDLE *handle)
{
    const D3D_FEATURE_LEVEL level = wanted_level;
    D3D_FEATURE_LEVEL selected;
    check(D3D11CreateDevice(adapter, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1,
        D3D11_SDK_VERSION, &creator, &selected, &creator_context), "CreateCreatorDevice");
    const UINT misc = share == SHARE_LEGACY ? D3D11_RESOURCE_MISC_SHARED :
        share == SHARE_KEYED ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX :
        D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    D3D11_TEXTURE2D_DESC desc = {ATLAS, ATLAS, 1, 1, texture_format, {1, 0},
        D3D11_USAGE_DEFAULT,
        /* An NT-handle share is made a render target as well. */
        static_cast<UINT>(share == SHARE_NT || texture_format == DXGI_FORMAT_B8G8R8A8_UNORM ?
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET :
            D3D11_BIND_SHADER_RESOURCE), 0, misc};
    check_share(creator->CreateTexture2D(&desc, nullptr, &created), "CreateSharedTexture");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    check(creator->CreateTexture2D(&desc, nullptr, &creator_readback), "CreateCreatorReadback");
    *handle = nullptr;
    if (share == SHARE_NT) {
        IDXGIResource1 *shared = nullptr;
        check_share(created->QueryInterface(__uuidof(IDXGIResource1),
            reinterpret_cast<void **>(&shared)), "QueryIDXGIResource1");
        check_share(shared->CreateSharedHandle(nullptr,
            DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, handle),
            "CreateSharedHandle");
        shared->Release();
    } else {
        IDXGIResource *shared = nullptr;
        check(created->QueryInterface(__uuidof(IDXGIResource),
            reinterpret_cast<void **>(&shared)), "QueryIDXGIResource");
        check_share(shared->GetSharedHandle(handle), "GetSharedHandle");
        shared->Release();
    }
    if (share != SHARE_LEGACY)
        check_share(created->QueryInterface(__uuidof(IDXGIKeyedMutex),
            reinterpret_cast<void **>(&creator_mutex)), "QueryCreatorKeyedMutex");
    creator_context->Flush();
}

// This device opens the shared atlas, and takes its keyed mutex if it has one.
static ID3D11Texture2D *open_atlas(HANDLE handle, Share share)
{
    ID3D11Texture2D *opened = nullptr;
    if (share == SHARE_NT) {
        ID3D11Device1 *device1 = nullptr;
        check_share(device->QueryInterface(__uuidof(ID3D11Device1),
            reinterpret_cast<void **>(&device1)), "QueryID3D11Device1");
        check_share(device1->OpenSharedResource1(handle, __uuidof(ID3D11Texture2D),
            reinterpret_cast<void **>(&opened)), "OpenSharedResource1");
        device1->Release();
    } else {
        check_share(device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D),
            reinterpret_cast<void **>(&opened)), "OpenSharedResource");
    }
    if (share != SHARE_LEGACY) {
        check_share(opened->QueryInterface(__uuidof(IDXGIKeyedMutex),
            reinterpret_cast<void **>(&device_mutex)), "QueryOpenedKeyedMutex");
        keyed(device_mutex, true);
    }
    return opened;
}

// The same PATCH as the creating device sees it. The caller has waited for this
// device's work.
static unsigned compare_creator(UINT seed, const char *what)
{
    if (device_mutex) {
        context->Flush();
        keyed(device_mutex, false);
        keyed(creator_mutex, true);
    }
    creator_context->CopyResource(creator_readback, created);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(creator_context->Map(creator_readback, 0, D3D11_MAP_READ, 0, &mapped), "MapCreator");
    unsigned wrong = 0;
    for (UINT y = 0; y < PATCH; ++y)
        for (UINT x = 0; x < PATCH; ++x) {
            UINT32 actual;
            std::memcpy(&actual, static_cast<char *>(mapped.pData) + y * mapped.RowPitch + x * 4, 4);
            if (actual != texel(seed, x, y)) {
                if (!wrong)
                    std::printf("first_wrong what=creator-view %s x=%u y=%u got=%08x want=%08x\n",
                        what, x, y, actual, texel(seed, x, y));
                ++wrong;
            }
        }
    creator_context->Unmap(creator_readback, 0);
    if (device_mutex) {
        keyed(creator_mutex, false);
        keyed(device_mutex, true);
    }
    std::printf("creator_view what=%s wrong=%u of %u\n", what, wrong, PATCH * PATCH);
    return wrong;
}

// The top-left PATCH of a texture, copied back and compared.
static unsigned compare_texture(ID3D11Texture2D *source, UINT seed, const char *what)
{
    const D3D11_BOX box = {0, 0, 0, PATCH, PATCH, 1};
    context->CopySubresourceRegion(readback_patch, 0, 0, 0, 0, source, 0, &box);
    return compare_staging(readback_patch, seed, what);
}

static unsigned compare_pixel(ID3D11Texture2D *source, UINT seed, const char *what)
{
    context->CopyResource(readback_pixel, source);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(context->Map(readback_pixel, 0, D3D11_MAP_READ, 0, &mapped), "MapWitness");
    UINT32 actual;
    std::memcpy(&actual, mapped.pData, 4);
    context->Unmap(readback_pixel, 0);
    if (actual == texel(seed, 0, 0)) return 0;
    std::printf("first_wrong what=%s got=%08x want=%08x\n", what, actual, texel(seed, 0, 0));
    return 1;
}

static ID3D11VertexShader *vertex_shader;
static ID3D11PixelShader *load_shader, *witness_shader;
static ID3D11RenderTargetView *load_view;

static void draw(ID3D11RenderTargetView *target, UINT extent, ID3D11PixelShader *pixel,
    ID3D11ShaderResourceView *source, UINT instances, ID3D11BlendState *blend)
{
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(extent), static_cast<float>(extent), 0, 1};
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(blend, nullptr, ~0u);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vertex_shader, nullptr, 0);
    context->PSSetShader(pixel, nullptr, 0);
    context->PSSetShaderResources(0, 1, &source);
    context->DrawInstanced(3, instances, 0, 0);
    ID3D11ShaderResourceView *none = nullptr;
    context->PSSetShaderResources(0, 1, &none);
}

enum Kind { WRITE, GPU_ORDER, READBACK };
static const char *const kind_names[] = {"write", "gpu-order", "readback"};

/* CreateTexture2D of a 256x256 default texture for each combination. Nothing is
 * opened: this only shows what is refused. */
static int share_matrix(IDXGIAdapter *adapter, D3D_DRIVER_TYPE type)
{
    static const struct { D3D_FEATURE_LEVEL level; const char *name; } levels[] = {
        {D3D_FEATURE_LEVEL_10_0, "10_0"}, {D3D_FEATURE_LEVEL_10_1, "10_1"}};
    static const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, "RGBA8"}, {DXGI_FORMAT_B8G8R8A8_UNORM, "BGRA8"}};
    static const struct { UINT bind; const char *name; } binds[] = {
        {D3D11_BIND_SHADER_RESOURCE, "SRV"}, {D3D11_BIND_RENDER_TARGET, "RT"},
        {D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, "SRV+RT"}};
    static const struct { UINT misc; const char *name; } shares[] = {
        {D3D11_RESOURCE_MISC_SHARED, "legacy"},
        {D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, "keyed"},
        {D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE, "nt"}};
    for (const auto &level : levels) {
        ID3D11Device *on = nullptr;
        ID3D11DeviceContext *on_context = nullptr;
        D3D_FEATURE_LEVEL selected;
        check(D3D11CreateDevice(adapter, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            &level.level, 1, D3D11_SDK_VERSION, &on, &selected, &on_context),
            "MatrixDevice");
        for (const auto &format : formats)
            for (const auto &bind : binds)
                for (const auto &share : shares) {
                    const D3D11_TEXTURE2D_DESC desc = {ATLAS, ATLAS, 1, 1, format.format,
                        {1, 0}, D3D11_USAGE_DEFAULT, bind.bind, 0, share.misc};
                    ID3D11Texture2D *made = nullptr;
                    const HRESULT hr = on->CreateTexture2D(&desc, nullptr, &made);
                    std::printf("matrix level=%s format=%s bind=%s share=%s "
                        "CreateTexture2D=0x%08lx\n", level.name, format.name, bind.name,
                        share.name, static_cast<unsigned long>(hr));
                    if (made) made->Release();
                }
        check(on->GetDeviceRemovedReason(), "MatrixDeviceRemovedReason");
        on_context->Release();
        on->Release();
    }
    return 0;
}

static int run_child_on(HANDLE handle, UINT rounds, bool warp)
{
    char self[MAX_PATH], command[MAX_PATH + 96];
    if (!GetModuleFileNameA(nullptr, self, sizeof(self))) return 2;
    std::snprintf(command, sizeof(command), "\"%s\" --rounds %u%s%s --open-handle %llx", self,
        rounds, warp ? " --warp" : "",
        texture_format == DXGI_FORMAT_B8G8R8A8_UNORM ? " --bgra" : "",
        static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(handle)));
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    SetHandleInformation(startup.hStdOutput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(startup.hStdError, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    PROCESS_INFORMATION child = {};
    if (!CreateProcessA(self, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
            &child)) {
        std::printf("CreateProcess=%lu\n", GetLastError());
        return 2;
    }
    DWORD code = 2;
    if (WaitForSingleObject(child.hProcess, 180000) != WAIT_OBJECT_0)
        TerminateProcess(child.hProcess, 2);
    else
        GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return static_cast<int>(code);
}

enum Probe {
    MAP_STAGING_IDLE,       // Map(WRITE) of a staging texture the GPU never used
    MAP_STAGING_DONOTWAIT,  // the same with D3D11_MAP_FLAG_DO_NOT_WAIT
    COPY_TO_IDLE,           // CopySubresourceRegion staging -> unused texture
    COPY_TO_SAMPLED,        // ... into the atlas queued draws are sampling
    UPDATE_IDLE,            // UpdateSubresource on an unused texture
    UPDATE_SAMPLED,         // ... on the sampled atlas
    MAP_STAGING_IN_FLIGHT,  // Map(WRITE) of a staging texture a queued copy reads
    MAP_READ_GPU_WRITTEN,   // Map(READ) of a copy of what queued work renders
    MAP_READ_DONOTWAIT,     // the same with D3D11_MAP_FLAG_DO_NOT_WAIT
    PROBES
};

static const struct { const char *name; Kind kind; } probes[PROBES] = {
    {"map-write-staging-idle", WRITE}, {"map-write-staging-donotwait", WRITE},
    {"copy-upload-idle", WRITE}, {"copy-upload-sampled", WRITE},
    {"update-texture-idle", WRITE}, {"update-texture-sampled", WRITE},
    {"map-write-staging-in-flight", GPU_ORDER},
    {"map-read-gpu-written", READBACK}, {"map-read-donotwait", READBACK},
};

int main(int argc, char **argv)
{
    UINT rounds = 3;
    bool require_no_wait = false, warp = false, use_opened = false, cross_process = false;
    bool matrix = false;
    Share share = SHARE_LEGACY;
    HANDLE inherited = nullptr; /* the child of --cross-process */
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-no-wait")) require_no_wait = true;
        else if (!std::strcmp(argv[i], "--warp")) warp = true;
        else if (!std::strcmp(argv[i], "--opened")) use_opened = true;
        else if (!std::strcmp(argv[i], "--opened-keyed")) { use_opened = true; share = SHARE_KEYED; }
        else if (!std::strcmp(argv[i], "--opened-nt")) { use_opened = true; share = SHARE_NT; }
        else if (!std::strcmp(argv[i], "--cross-process")) cross_process = true;
        else if (!std::strcmp(argv[i], "--share-matrix")) matrix = true;
        else if (!std::strcmp(argv[i], "--bgra")) {
            texture_format = DXGI_FORMAT_B8G8R8A8_UNORM;
            wanted_level = D3D_FEATURE_LEVEL_10_1;
        }
        else if (!std::strcmp(argv[i], "--open-handle") && i + 1 < argc)
            inherited = reinterpret_cast<HANDLE>(
                static_cast<ULONG_PTR>(std::strtoull(argv[++i], nullptr, 16)));
        else if (!std::strcmp(argv[i], "--rounds") && i + 1 < argc) rounds = std::atoi(argv[++i]);
        else return 2;
    }
    if (!rounds || rounds > MAX_ROUNDS) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
        /* A DXGI 1.1 factory: on an adapter from CreateDXGIFactory the runtime
         * refuses every keyed-mutex and NT-handle share with E_INVALIDARG. */
        IDXGIFactory1 *factory = nullptr;
        check(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory)),
            "CreateDXGIFactory1");
        for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC info = {};
            adapter->GetDesc(&info);
            if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
            adapter->Release();
            adapter = nullptr;
        }
        if (!adapter) { std::puts("Open Source vGPU adapter not found"); return 2; }
    }
    const D3D_FEATURE_LEVEL level = wanted_level;
    D3D_FEATURE_LEVEL selected;
    const D3D_DRIVER_TYPE driver_type = warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN;
    if (matrix) return share_matrix(adapter, driver_type);
    if (cross_process) {
        /* This process only creates the atlas, and reads it back at the end. */
        HANDLE handle;
        create_shared_atlas(adapter, driver_type, SHARE_LEGACY, &handle);
        std::printf("creator pid=%lu shared handle=%p\n", GetCurrentProcessId(), handle);
        const int child = run_child_on(handle, rounds, warp);
        std::printf("child exit=%d\n", child);
        if (child) return child;
        device = creator;
        context = creator_context;
        /* The last thing the child put in the atlas: the old bytes of the last
         * probe's last round. */
        const UINT last = 2 + (PROBES - 1) * 2 * MAX_ROUNDS + (rounds - 1) * 2;
        const unsigned wrong = compare_creator(last, "after-the-child");
        std::printf("summary creator wrong=%u\n", wrong);
        if (wrong) return 1;
        std::puts("PASS cross-process");
        return 0;
    }
    check(D3D11CreateDevice(adapter, driver_type, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device, &selected, &context),
        "D3D11CreateDevice");
    if (!warp && !osvgpu_test_adapter_identity(device, adapter)) return 2;

    ID3DBlob *code = nullptr;
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &code, nullptr), "CompileVS");
    check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
        &vertex_shader), "CreateVertexShader");
    const D3D11_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
        D3D11_INPUT_PER_VERTEX_DATA, 0};
    ID3D11InputLayout *layout;
    check(device->CreateInputLayout(&element, 1, code->GetBufferPointer(), code->GetBufferSize(),
        &layout), "CreateInputLayout");
    const char *const entries[] = {"load", "witness"};
    ID3D11PixelShader **pixel_shaders[] = {&load_shader, &witness_shader};
    for (UINT i = 0; i < 2; ++i) {
        ID3DBlob *pixel = nullptr;
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            "ps_4_0", 0, 0, &pixel, nullptr), "CompilePS");
        check(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr,
            pixel_shaders[i]), "CreatePixelShader");
    }
    const float triangle[] = {-1, -1, -1, 3, 3, -1};
    const D3D11_BUFFER_DESC vertex_desc = {sizeof(triangle), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA vertex_data = {triangle, 0, 0};
    ID3D11Buffer *vertices;
    check(device->CreateBuffer(&vertex_desc, &vertex_data, &vertices), "CreateBuffer");

    ID3D11Texture2D *atlas;
    if (inherited) {
        atlas = open_atlas(inherited, SHARE_LEGACY);
        std::printf("opener pid=%lu\n", GetCurrentProcessId());
    } else if (use_opened) {
        HANDLE handle;
        create_shared_atlas(adapter, driver_type, share, &handle);
        atlas = open_atlas(handle, share);
    } else {
        atlas = texture(ATLAS, ATLAS, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0);
    }
    std::printf("format=%s level=0x%x\n",
        texture_format == DXGI_FORMAT_B8G8R8A8_UNORM ? "BGRA8" : "RGBA8",
        static_cast<unsigned>(wanted_level));
    std::printf("atlas=%s\n", inherited ? "opened-from-another-process" : !use_opened ? "local" :
        share == SHARE_LEGACY ? "opened-shared" : share == SHARE_KEYED ? "opened-keyed-mutex" :
        "opened-nt-handle");
    ID3D11Texture2D *unused = texture(ATLAS, ATLAS, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0);
    ID3D11Texture2D *load_target = texture(LOAD_SIZE, LOAD_SIZE, D3D11_USAGE_DEFAULT,
        D3D11_BIND_RENDER_TARGET, 0);
    ID3D11Texture2D *witness_before = texture(1, 1, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0);
    ID3D11Texture2D *witness_after = texture(1, 1, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0);
    ID3D11Texture2D *upload = texture(PATCH, PATCH, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_WRITE);
    ID3D11Texture2D *in_flight = texture(PATCH, PATCH, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_WRITE);
    ID3D11Texture2D *in_flight_copy = texture(ATLAS, ATLAS, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0);
    ID3D11Texture2D *readback_control = texture(1, 1, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ);
    readback_patch = texture(PATCH, PATCH, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ);
    readback_pixel = texture(1, 1, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ);
    ID3D11ShaderResourceView *atlas_view;
    check(device->CreateShaderResourceView(atlas, nullptr, &atlas_view), "CreateSRV");
    ID3D11RenderTargetView *before_view, *after_view;
    check(device->CreateRenderTargetView(load_target, nullptr, &load_view), "CreateLoadRTV");
    check(device->CreateRenderTargetView(witness_before, nullptr, &before_view), "CreateRTV");
    check(device->CreateRenderTargetView(witness_after, nullptr, &after_view), "CreateRTV");
    const D3D11_SAMPLER_DESC sampler_desc = {D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *sampler;
    check(device->CreateSamplerState(&sampler_desc, &sampler), "CreateSamplerState");
    // Additive blending keeps the load draws from being discarded early.
    D3D11_BLEND_DESC blend_desc = {};
    blend_desc.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    ID3D11BlendState *additive;
    check(device->CreateBlendState(&blend_desc, &additive), "CreateBlendState");
    const D3D11_RASTERIZER_DESC raster_desc = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0,
        TRUE, FALSE, FALSE, FALSE};
    ID3D11RasterizerState *raster;
    check(device->CreateRasterizerState(&raster_desc, &raster), "CreateRasterizerState");
    const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    check(device->CreateQuery(&query_desc, &query), "CreateQuery");

    const UINT stride = 8, zero = 0;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &zero);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->PSSetSamplers(0, 1, &sampler);
    context->RSSetState(raster);

    const D3D11_BOX patch_box = {0, 0, 0, PATCH, PATCH, 1};
    context->UpdateSubresource(atlas, 0, &patch_box, pattern(1).data(), PATCH * 4, 0);
    draw(load_view, LOAD_SIZE, load_shader, atlas_view, 1, additive);
    wait_idle();
    // Scale the load to about 60 ms, well under the two second timeout.
    double start = now_ms();
    draw(load_view, LOAD_SIZE, load_shader, atlas_view, 64, additive);
    wait_idle();
    const double sample_ms = now_ms() - start;
    const UINT instances = static_cast<UINT>(std::min(8192.0,
        std::max(64.0, 64.0 * 60.0 / std::max(sample_ms, 0.5))));
    std::printf("load instances=%u sample_64_ms=%.2f\n", instances, sample_ms);

    unsigned gated = 0;
    for (UINT probe = 0; probe < PROBES; ++probe) {
        double call_ms[MAX_ROUNDS], load_ms[MAX_ROUNDS], setup_copy_ms[MAX_ROUNDS];
        unsigned still_drawing = 0, wrong = 0;
        for (UINT round = 0; round < rounds; ++round) {
            const UINT old_seed = 2 + probe * 2 * MAX_ROUNDS + round * 2, new_seed = old_seed + 1;
            const std::vector<UINT32> old_bytes = pattern(old_seed), new_bytes = pattern(new_seed);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            const bool sampled = probe == COPY_TO_SAMPLED || probe == UPDATE_SAMPLED;
            const bool donotwait = probe == MAP_STAGING_DONOTWAIT || probe == MAP_READ_DONOTWAIT;
            // Everything a probe starts from is in place and idle.
            context->UpdateSubresource(atlas, 0, &patch_box, old_bytes.data(), PATCH * 4, 0);
            context->UpdateSubresource(unused, 0, &patch_box, old_bytes.data(), PATCH * 4, 0);
            if (probe == COPY_TO_IDLE || probe == COPY_TO_SAMPLED) {
                check(context->Map(upload, 0, D3D11_MAP_WRITE, 0, &mapped), "PrepareUpload");
                write_rows(mapped, new_bytes);
                context->Unmap(upload, 0);
            } else if (probe == MAP_STAGING_IN_FLIGHT) {
                check(context->Map(in_flight, 0, D3D11_MAP_WRITE, 0, &mapped), "PrepareInFlight");
                write_rows(mapped, old_bytes);
                context->Unmap(in_flight, 0);
            }
            wait_idle();

            start = now_ms();
            draw(load_view, LOAD_SIZE, load_shader, atlas_view, instances, additive);
            if (sampled) draw(before_view, 1, witness_shader, atlas_view, 1, nullptr);
            if (probe == MAP_READ_GPU_WRITTEN || probe == MAP_READ_DONOTWAIT)
                draw(before_view, 1, witness_shader, atlas_view, 1, nullptr);
            // A driver that copies on the CPU waits here, before the timed Map,
            // so the copy these probes set up is timed too.
            const double copy_start = now_ms();
            if (probe == MAP_STAGING_IN_FLIGHT)
                context->CopySubresourceRegion(in_flight_copy, 0, 0, 0, 0, in_flight, 0, nullptr);
            if (probe == MAP_READ_GPU_WRITTEN || probe == MAP_READ_DONOTWAIT)
                context->CopyResource(readback_control, witness_before);
            setup_copy_ms[round] = now_ms() - copy_start;
            context->Flush();

            ID3D11Texture2D *destination = sampled ? atlas : unused;
            HRESULT map_result = S_OK;
            const double queued = now_ms();
            if (probe == MAP_STAGING_IDLE || probe == MAP_STAGING_DONOTWAIT ||
                    probe == MAP_STAGING_IN_FLIGHT) {
                ID3D11Texture2D *mapped_texture = probe == MAP_STAGING_IN_FLIGHT ? in_flight : upload;
                map_result = context->Map(mapped_texture, 0, D3D11_MAP_WRITE,
                    donotwait ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0, &mapped);
            } else if (probe == COPY_TO_IDLE || probe == COPY_TO_SAMPLED) {
                context->CopySubresourceRegion(destination, 0, 0, 0, 0, upload, 0, nullptr);
            } else if (probe == UPDATE_IDLE || probe == UPDATE_SAMPLED) {
                context->UpdateSubresource(destination, 0, &patch_box, new_bytes.data(), PATCH * 4, 0);
            } else {
                map_result = context->Map(readback_control, 0, D3D11_MAP_READ,
                    donotwait ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0, &mapped);
            }
            call_ms[round] = now_ms() - queued;

            if (map_result == DXGI_ERROR_WAS_STILL_DRAWING && donotwait) {
                ++still_drawing;
            } else if (probe == MAP_STAGING_IDLE || probe == MAP_STAGING_DONOTWAIT ||
                    probe == MAP_STAGING_IN_FLIGHT) {
                check(map_result, "ProbeMapWrite");
                write_rows(mapped, new_bytes);
                context->Unmap(probe == MAP_STAGING_IN_FLIGHT ? in_flight : upload, 0);
            } else if (probe >= MAP_READ_GPU_WRITTEN) {
                check(map_result, "ProbeMapRead");
                UINT32 actual;
                std::memcpy(&actual, mapped.pData, 4);
                context->Unmap(readback_control, 0);
                // The map returned data, so it must be the finished data.
                if (actual != texel(old_seed, 0, 0)) {
                    std::printf("first_wrong what=%s got=%08x want=%08x\n", probes[probe].name,
                        actual, texel(old_seed, 0, 0));
                    ++wrong;
                }
            }
            if (sampled) draw(after_view, 1, witness_shader, atlas_view, 1, nullptr);
            wait_idle();
            load_ms[round] = now_ms() - start;

            if (sampled) {
                wrong += compare_pixel(witness_before, old_seed, "draw-before-upload");
                wrong += compare_pixel(witness_after, new_seed, "draw-after-upload");
                wrong += compare_texture(atlas, new_seed, probes[probe].name);
                if (use_opened) wrong += compare_creator(new_seed, probes[probe].name);
            } else if (probe == COPY_TO_IDLE || probe == UPDATE_IDLE) {
                wrong += compare_texture(unused, new_seed, probes[probe].name);
            } else if (probe == MAP_STAGING_IDLE ||
                    (probe == MAP_STAGING_DONOTWAIT && map_result == S_OK)) {
                context->CopySubresourceRegion(unused, 0, 0, 0, 0, upload, 0, nullptr);
                wrong += compare_texture(unused, new_seed, probes[probe].name);
            } else if (probe == MAP_STAGING_IN_FLIGHT) {
                // The queued copy ran with the bytes from before the Map.
                wrong += compare_texture(in_flight_copy, old_seed, "copy-before-map");
                context->CopySubresourceRegion(unused, 0, 0, 0, 0, in_flight, 0, nullptr);
                wrong += compare_texture(unused, new_seed, probes[probe].name);
            }
        }
        std::sort(call_ms, call_ms + rounds);
        std::sort(load_ms, load_ms + rounds);
        std::sort(setup_copy_ms, setup_copy_ms + rounds);
        const double call = call_ms[rounds / 2], work = load_ms[rounds / 2];
        const double setup_copy = setup_copy_ms[rounds / 2];
        // A load too short to tell apart from call overhead proves nothing.
        const bool measurable = work >= 20.0;
        const bool waited = call + setup_copy > work / 4.0;
        // Reporting a texture the GPU does not use as busy is not a wait, but
        // the application cannot upload either.
        const bool false_busy = probe == MAP_STAGING_DONOTWAIT && still_drawing;
        const char *result = !measurable ? "unmeasurable" : false_busy ? "false-busy" :
            waited ? "waited" : "no-wait";
        std::printf("probe name=%s kind=%s call_ms=%.3f call_max_ms=%.3f setup_copy_ms=%.3f "
            "gpu_work_ms=%.1f still_drawing=%u/%u wrong=%u result=%s\n", probes[probe].name,
            kind_names[probes[probe].kind], call, call_ms[rounds - 1], setup_copy, work,
            still_drawing, rounds, wrong, result);
        wrong_total += wrong;
        if (probes[probe].kind == WRITE && (!measurable || waited || false_busy)) ++gated;
        check(device->GetDeviceRemovedReason(), "DeviceRemovedReason");
    }
    if (device_mutex) {
        context->Flush();
        keyed(device_mutex, false);
    }
    std::printf("summary wrong=%u write_probes_waited=%u\n", wrong_total, gated);
    if (wrong_total) return 1;
    if (require_no_wait && gated) return 3;
    std::puts("PASS");
    return 0;
}
