// SPDX-License-Identifier: MIT
// A process that keeps creating Direct3D devices, as LogonUI does after a device
// is removed: each cycle creates a device on the vGPU, creates a vertex and a
// pixel shader (which makes the driver compile them) and releases everything.
// The thread-local storage slots left to the process must not run down.
//
// Usage: test_d3d11_device_cycle [cycles]   (default 1500)
// Exit 0: all cycles ran and the free slot count held. Exit 1: it fell.
// Exit 2: setup failure. A driver that leaks a slot per cycle ends the process
// before the last cycle.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_test_adapter.hpp"

static const char shader[] = R"(
float4 vs(float2 p : POSITION) : SV_Position { return float4(p, 0, 1); }
float4 ps() : SV_Target { return float4(0.25, 0.5, 0.75, 1); }
)";

static void check(HRESULT hr, const char *operation, unsigned cycle)
{
    if (FAILED(hr)) {
        std::printf("cycle %u: %s failed (0x%08lx)\n", cycle, operation, static_cast<unsigned long>(hr));
        std::exit(2);
    }
}

static int free_tls_slots()
{
    static DWORD held[2048];
    int count = 0;
    while (count < 2048 && (held[count] = TlsAlloc()) != TLS_OUT_OF_INDEXES) ++count;
    for (int i = 0; i < count; ++i) TlsFree(held[i]);
    return count;
}

int main(int argc, char **argv)
{
    const unsigned cycles = argc == 2 ? std::atoi(argv[1]) : 1500;
    if (argc > 2 || cycles < 20) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    ID3DBlob *vs_code = nullptr, *ps_code = nullptr;
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &vs_code, nullptr), "CompileVS", 0);
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0,
        &ps_code, nullptr), "CompilePS", 0);
    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    check(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)),
        "CreateDXGIFactory", 0);
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC info = {};
        adapter->GetDesc(&info);
        if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
        adapter->Release();
        adapter = nullptr;
    }
    if (!adapter) { std::puts("Open Source vGPU adapter not found"); return 2; }

    std::printf("start: free TLS slots %d\n", free_tls_slots());
    // The first cycles load the runtime and driver; the count is taken after them.
    const unsigned settled = 10;
    int baseline = 0, lowest = 0;
    const ULONGLONG began = GetTickCount64();
    for (unsigned cycle = 1; cycle <= cycles; ++cycle) {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
        D3D_FEATURE_LEVEL selected;
        ID3D11Device *device = nullptr;
        ID3D11DeviceContext *context = nullptr;
        check(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
            D3D11_SDK_VERSION, &device, &selected, &context), "D3D11CreateDevice", cycle);
        if (cycle == 1 && !osvgpu_test_adapter_identity(device, adapter)) return 2;
        ID3D11VertexShader *vs = nullptr;
        ID3D11PixelShader *ps = nullptr;
        check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr,
            &vs), "CreateVertexShader", cycle);
        check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr,
            &ps), "CreatePixelShader", cycle);
        const bool compiler_loaded = GetModuleHandleW(L"osvgpu-shader-compiler.dll") != nullptr;
        vs->Release();
        ps->Release();
        context->ClearState();
        context->Flush();
        context->Release();
        const ULONG remaining = device->Release();
        if (remaining) { std::printf("cycle %u: %lu device references left\n", cycle, remaining); return 2; }
        const bool report = cycle <= 3 || cycle % 100 == 0 || cycle == cycles;
        if (report || cycle == settled || cycle % 25 == 0) {
            const int slots = free_tls_slots();
            if (cycle == settled) baseline = lowest = slots;
            if (cycle > settled && slots < lowest) lowest = slots;
            if (report)
                std::printf("cycle %u: free TLS slots %d, compiler loaded with the device %d, after it %d, "
                    "%llu ms\n", cycle, slots, compiler_loaded,
                    GetModuleHandleW(L"osvgpu-shader-compiler.dll") != nullptr, GetTickCount64() - began);
        }
    }
    const int final_slots = free_tls_slots();
    // Windows itself may take a few slots as its thread pools grow.
    const bool held = final_slots >= baseline - 8 && lowest >= baseline - 8;
    std::printf("%s: %u cycles, free TLS slots %d after cycle %u, lowest %d, %d at the end\n",
        held ? "PASS" : "FAIL", cycles, baseline, settled, lowest, final_slots);
    return held ? 0 : 1;
}
