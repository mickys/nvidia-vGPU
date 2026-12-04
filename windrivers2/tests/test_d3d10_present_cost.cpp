// SPDX-License-Identifier: MIT
//
// Per-frame cost of presenting depth-tested D3D10 rendering into a windowed
// swap chain on the OSVGPU adapter.
//
// Usage: test_d3d10_present_cost WIDTH HEIGHT PAIRS depth|nodepth MODE FRAMES
//   PAIRS   draw pairs per frame (each pair covers the whole target twice)
//   MODE    OSVGPU_GPU_COLOR_COPY for this process: "default" removes the
//           variable (the installed driver's default), otherwise 0, 1 or 2
//   FRAMES  timed frames, after 8 warm-up frames
//
// Each timed frame is: clear, PAIRS * 2 draws, Present(0,0), then wait for a
// D3D10 event query, so the frame time includes the GPU work. After timing,
// the program reads the whole back buffer back and checks every pixel:
// two full-screen frames (one per depth parity) and one half-screen draw,
// which must keep the clear colour outside the triangle.
#include "native_harness/d3d.h"
#include <windows.h>
#include <d3d10.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>
#include <cstring>
#include <wchar.h>

namespace {

constexpr UINT kWarmup = 8;
constexpr UINT kMaxFrames = 2000;
constexpr UINT kRed = 0xff0000ffu, kGreen = 0xff00ff00u, kBlue = 0xffff0000u;

bool check(const char *operation, HRESULT status)
{
    if (FAILED(status))
        printf("%s failed hr=0x%08lx\n", operation, static_cast<unsigned long>(status));
    return SUCCEEDED(status);
}

int compare_ticks(const void *left, const void *right)
{
    const LONGLONG a = *static_cast<const LONGLONG *>(left);
    const LONGLONG b = *static_cast<const LONGLONG *>(right);
    return (a > b) - (a < b);
}

void report(const char *label, LONGLONG *samples, UINT count, LONGLONG frequency)
{
    LONGLONG sum = 0;
    for (UINT i = 0; i < count; ++i) sum += samples[i];
    qsort(samples, count, sizeof(samples[0]), compare_ticks);
    const double us = 1000000.0 / frequency;
    printf("%s MedianUs=%.1f P95Us=%.1f MeanUs=%.1f\n", label,
        (samples[(count - 1) / 2] + samples[count / 2]) * 0.5 * us,
        samples[(count * 95 + 99) / 100 - 1] * us, sum * us / count);
}

struct scene {
    ID3D10Device *device = nullptr;
    IDXGISwapChain *swap = nullptr;
    ID3D10Texture2D *buffer = nullptr, *depth = nullptr, *readback = nullptr;
    ID3D10RenderTargetView *rtv = nullptr;
    ID3D10DepthStencilView *dsv = nullptr;
    ID3D10VertexShader *vs = nullptr;
    ID3D10PixelShader *ps = nullptr;
    ID3D10InputLayout *layout = nullptr;
    ID3D10Buffer *vertices = nullptr;
    ID3D10DepthStencilState *states[2] = {};
    ID3D10Query *event = nullptr;
    UINT width = 0, height = 0;
    bool use_depth = false;

    bool initialize()
    {
        if (!check("GetBuffer", swap->GetBuffer(0, __uuidof(ID3D10Texture2D),
                reinterpret_cast<void **>(&buffer))) ||
            !check("CreateRTV", device->CreateRenderTargetView(buffer, nullptr, &rtv)))
            return false;
        D3D10_TEXTURE2D_DESC desc = {};
        buffer->GetDesc(&desc);
        D3D10_TEXTURE2D_DESC staging = desc;
        staging.Usage = D3D10_USAGE_STAGING;
        staging.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
        staging.BindFlags = 0;
        staging.MiscFlags = 0;
        if (!check("CreateReadback", device->CreateTexture2D(&staging, nullptr, &readback)))
            return false;
        if (use_depth) {
            desc.BindFlags = D3D10_BIND_DEPTH_STENCIL;
            desc.Format = DXGI_FORMAT_D32_FLOAT;
            desc.MiscFlags = 0;
            if (!check("CreateDepth", device->CreateTexture2D(&desc, nullptr, &depth)) ||
                !check("CreateDSV", device->CreateDepthStencilView(depth, nullptr, &dsv)))
                return false;
            for (UINT i = 0; i < 2; ++i) {
                D3D10_DEPTH_STENCIL_DESC state = {};
                state.DepthEnable = TRUE;
                state.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL;
                state.DepthFunc = i ? D3D10_COMPARISON_GREATER : D3D10_COMPARISON_LESS;
                if (!check("CreateDepthState", device->CreateDepthStencilState(&state, &states[i])))
                    return false;
            }
        }
        HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr,
            LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!compiler) return false;
        decltype(&D3DCompile) compile = nullptr;
        FARPROC entry = GetProcAddress(compiler, "D3DCompile");
        memcpy(&compile, &entry, sizeof(compile));
        const char source[] =
            "float4 vs(float4 p:POSITION):SV_Position{return p;}"
            "float4 ps(float4 p:SV_Position):SV_Target{return p.z<0.5?float4(1,0,0,1):float4(0,1,0,1);}";
        const D3D10_INPUT_ELEMENT_DESC element = {
            "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0};
        ID3DBlob *v = nullptr, *p = nullptr;
        const bool compiled = compile &&
            check("CompileVS", compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr,
                "vs", "vs_4_0", 0, 0, &v, nullptr)) &&
            check("CompilePS", compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr,
                "ps", "ps_4_0", 0, 0, &p, nullptr)) &&
            check("CreateVS", device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), &vs)) &&
            check("CreatePS", device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), &ps)) &&
            check("CreateLayout", device->CreateInputLayout(&element, 1, v->GetBufferPointer(),
                v->GetBufferSize(), &layout));
        if (v) v->Release();
        if (p) p->Release();
        FreeLibrary(compiler);
        if (!compiled) return false;
        /* 0..2 full screen at z .25, 3..5 full screen at z .75, 6..8 the
         * lower-left half at z .25. */
        const FLOAT positions[][4] = {
            {-1, -1, .25f, 1}, {-1, 3, .25f, 1}, {3, -1, .25f, 1},
            {-1, -1, .75f, 1}, {-1, 3, .75f, 1}, {3, -1, .75f, 1},
            {-1, -1, .25f, 1}, {-1, 1, .25f, 1}, {1, -1, .25f, 1},
        };
        D3D10_BUFFER_DESC vertex_desc = {};
        vertex_desc.ByteWidth = sizeof(positions);
        vertex_desc.Usage = D3D10_USAGE_IMMUTABLE;
        vertex_desc.BindFlags = D3D10_BIND_VERTEX_BUFFER;
        const D3D10_SUBRESOURCE_DATA initial = {positions, 0, 0};
        if (!check("CreateVertices", device->CreateBuffer(&vertex_desc, &initial, &vertices)))
            return false;
        const D3D10_QUERY_DESC query = {D3D10_QUERY_EVENT, 0};
        if (!check("CreateEventQuery", device->CreateQuery(&query, &event)))
            return false;
        const D3D10_VIEWPORT viewport = {0, 0, width, height, 0.f, 1.f};
        device->RSSetViewports(1, &viewport);
        const UINT stride = sizeof(positions[0]), offset = 0;
        device->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
        device->IASetInputLayout(layout);
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        device->VSSetShader(vs);
        device->PSSetShader(ps);
        return true;
    }

    void begin(UINT parity)
    {
        const FLOAT blue[] = {0.f, 0.f, 1.f, 1.f};
        device->OMSetRenderTargets(1, &rtv, dsv);
        device->ClearRenderTargetView(rtv, blue);
        if (use_depth) {
            device->OMSetDepthStencilState(states[parity], 0);
            device->ClearDepthStencilView(dsv, D3D10_CLEAR_DEPTH, parity ? 0.f : 1.f, 0);
        }
    }

    bool wait_idle()
    {
        event->End();
        BOOL done = FALSE;
        const ULONGLONG deadline = GetTickCount64() + 10000;
        for (;;) {
            const HRESULT status = event->GetData(&done, sizeof(done), 0);
            if (status == S_OK && done) return true;
            if (FAILED(status)) return check("EventGetData", status);
            if (GetTickCount64() > deadline) {
                printf("Event query timed out\n");
                return false;
            }
            SwitchToThread();
        }
    }

    /* inside(x, y) selects the expected colour: first, outside, or neither
     * (pixels within one row of the diagonal edge are skipped). */
    bool verify(const char *label, UINT first, UINT outside, bool half)
    {
        device->CopyResource(readback, buffer);
        D3D10_MAPPED_TEXTURE2D map = {};
        if (!check("ReadbackMap", readback->Map(0, D3D10_MAP_READ, 0, &map)))
            return false;
        UINT bad = 0, checked = 0, bad_x = 0, bad_y = 0, bad_value = 0;
        for (UINT y = 0; y < height; ++y) {
            const UINT *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(map.pData) + static_cast<SIZE_T>(y) * map.RowPitch);
            for (UINT x = 0; x < width; ++x) {
                UINT expected = first;
                if (half) {
                    /* Lower-left of the diagonal from (0,0) to (width,height). */
                    const LONGLONG side = static_cast<LONGLONG>(y) * width -
                        static_cast<LONGLONG>(x) * height;
                    const LONGLONG edge = 2ll * (width > height ? width : height);
                    if (side > -edge && side < edge) continue;
                    expected = side > 0 ? first : outside;
                }
                ++checked;
                if (row[x] != expected && !bad++) {
                    bad_x = x;
                    bad_y = y;
                    bad_value = row[x];
                }
            }
        }
        readback->Unmap(0);
        printf("Verify %s checked=%u wrong=%u", label, checked, bad);
        if (bad) printf(" first=%u,%u value=0x%08x", bad_x, bad_y, bad_value);
        printf("\n");
        return !bad && checked;
    }

    ~scene()
    {
        if (event) event->Release();
        for (auto *state : states) if (state) state->Release();
        if (vertices) vertices->Release();
        if (layout) layout->Release();
        if (ps) ps->Release();
        if (vs) vs->Release();
        if (dsv) dsv->Release();
        if (depth) depth->Release();
        if (rtv) rtv->Release();
        if (readback) readback->Release();
        if (buffer) buffer->Release();
        if (swap) swap->Release();
        if (device) device->Release();
    }
};

int run(IDXGIFactory *factory, HWND window, UINT pairs,
    UINT frames, scene &s)
{
    DXGI_SWAP_CHAIN_DESC desc = {};
    desc.BufferDesc.Width = s.width;
    desc.BufferDesc.Height = s.height;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    if (!check("CreateSwapChain", factory->CreateSwapChain(s.device, &desc, &s.swap)) ||
        !s.initialize())
        return 2;
    LARGE_INTEGER frequency = {};
    QueryPerformanceFrequency(&frequency);
    static LONGLONG frame_ticks[kMaxFrames], draw_ticks[kMaxFrames], present_ticks[kMaxFrames];
    LARGE_INTEGER run_start = {}, run_end = {};
    UINT occluded = 0;
    auto draw_pairs = [&] {
        for (UINT pair = 0; pair < pairs; ++pair) {
            s.device->Draw(3, 0);
            s.device->Draw(3, 3);
        }
    };
    for (UINT frame = 0; frame < kWarmup + frames; ++frame) {
        MSG message = {};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        if (frame == kWarmup) QueryPerformanceCounter(&run_start);
        LARGE_INTEGER start, drawn, presented, idle;
        QueryPerformanceCounter(&start);
        s.begin(frame & 1u);
        draw_pairs();
        QueryPerformanceCounter(&drawn);
        const HRESULT status = s.swap->Present(0, 0);
        QueryPerformanceCounter(&presented);
        if (!check("Present", status) ||
            !check("DeviceStatus", s.device->GetDeviceRemovedReason()) || !s.wait_idle())
            return 1;
        QueryPerformanceCounter(&idle);
        if (status == DXGI_STATUS_OCCLUDED) ++occluded;
        if (frame >= kWarmup) {
            frame_ticks[frame - kWarmup] = idle.QuadPart - start.QuadPart;
            draw_ticks[frame - kWarmup] = drawn.QuadPart - start.QuadPart;
            present_ticks[frame - kWarmup] = presented.QuadPart - drawn.QuadPart;
        }
    }
    QueryPerformanceCounter(&run_end);
    printf("Occluded=%u\n", occluded);
    report("FrameTotal", frame_ticks, frames, frequency.QuadPart);
    report("ClearAndDraws", draw_ticks, frames, frequency.QuadPart);
    report("PresentCall", present_ticks, frames, frequency.QuadPart);
    printf("FramesPerSecond=%.1f\n",
        frames * static_cast<double>(frequency.QuadPart) / (run_end.QuadPart - run_start.QuadPart));
    bool ok = !occluded;
    /* Without depth the last full-screen draw (green) wins. */
    for (UINT parity = 0; parity < 2; ++parity) {
        s.begin(parity);
        draw_pairs();
        const UINT expected = s.use_depth && !parity ? kRed : kGreen;
        ok = s.verify(parity ? "full-greater" : "full-less", expected, expected, false) && ok;
    }
    s.begin(0);
    s.device->Draw(3, 6);
    ok = s.verify("half", kRed, kBlue, true) && ok;
    return check("FinalDeviceStatus", s.device->GetDeviceRemovedReason()) && ok ? 0 : 1;
}

struct present_args {
    UINT width, height, pairs, frames;
    bool use_depth;
    const char *copy_mode;
};

bool number(const char *arg, UINT min, UINT max, UINT &value)
{
    if (!*arg || std::strspn(arg, "0123456789") != std::strlen(arg))
        return false;
    const unsigned long parsed = std::strtoul(arg, nullptr, 10);
    if (parsed < min || parsed > max)
        return false;
    value = static_cast<UINT>(parsed);
    return true;
}

int parse_present(int argc, char *const argv[], void *data)
{
    auto &args = *static_cast<present_args *>(data);
    if (args.copy_mode || argc < 6 ||
        !number(argv[0], 64, 4096, args.width) || !number(argv[1], 64, 4096, args.height) ||
        !number(argv[2], 1, 64, args.pairs) || !number(argv[5], 1, kMaxFrames, args.frames))
        return 0;
    args.use_depth = !std::strcmp(argv[3], "depth");
    if (!args.use_depth && std::strcmp(argv[3], "nodepth"))
        return 0;
    if (std::strcmp(argv[4], "default") && std::strcmp(argv[4], "0") &&
        std::strcmp(argv[4], "1") && std::strcmp(argv[4], "2"))
        return 0;
    args.copy_mode = argv[4];
    return 6;
}

int finish(const char *label, int status)
{
    probe_result(stdout, label, status == 0);
    return probe_finish(stdout, status);
}

} // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    present_args args{};
    probe_options options{};
    if (!probe_parse(argc, argv, parse_present, &args, &options) || !args.copy_mode ||
        options.adapter != PROBE_OURS)
        return finish("arguments", 2);

    const bool default_mode = !std::strcmp(args.copy_mode, "default");
    if (!SetEnvironmentVariableA("OSVGPU_GPU_COLOR_COPY", default_mode ? nullptr : args.copy_mode) &&
        GetLastError() != ERROR_ENVVAR_NOT_FOUND)
        return finish("environment", 2);

    scene s;
    if (FAILED(probe_d3d10_create(PROBE_OURS,
            D3D10_CREATE_DEVICE_SINGLETHREADED | D3D10_CREATE_DEVICE_BGRA_SUPPORT, &s.device)) ||
        !GetModuleHandleW(L"osvgpu-wddm-umd.dll"))
        return finish("device creation", 2);

    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory *factory = nullptr;
    HRESULT hr = s.device->QueryInterface(IID_PPV_ARGS(&dxgi));
    if (SUCCEEDED(hr)) {
        hr = dxgi->GetAdapter(&adapter);
        dxgi->Release();
    }
    if (SUCCEEDED(hr))
        hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        if (adapter) adapter->Release();
        return finish("display setup", 2);
    }

    int x = 0, y = 0;
    bool attached = false;
    for (UINT index = 0; !attached; ++index) {
        IDXGIOutput *output = nullptr;
        if (adapter->EnumOutputs(index, &output) != S_OK) break;
        DXGI_OUTPUT_DESC info = {};
        if (SUCCEEDED(output->GetDesc(&info)) && info.AttachedToDesktop) {
            x = info.DesktopCoordinates.left;
            y = info.DesktopCoordinates.top;
            attached = true;
            printf("Output rect=%ld,%ld,%ld,%ld\n", info.DesktopCoordinates.left,
                info.DesktopCoordinates.top, info.DesktopCoordinates.right,
                info.DesktopCoordinates.bottom);
        }
        output->Release();
    }
    adapter->Release();

    WNDCLASSW window_class = {};
    window_class.lpfnWndProc = DefWindowProcW;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"OSVGPU-Present-Cost";
    HWND window = nullptr;
    if (attached && RegisterClassW(&window_class))
        window = CreateWindowExW(WS_EX_TOPMOST, window_class.lpszClassName,
            L"OSVGPU present cost", WS_POPUP, x, y, args.width, args.height,
            nullptr, nullptr, window_class.hInstance, nullptr);
    if (!window) {
        factory->Release();
        return finish("display setup", 2);
    }

    printf("Config width=%u height=%u pairs=%u depth=%u copy_mode=%s frames=%u\n",
        args.width, args.height, args.pairs, args.use_depth, args.copy_mode, args.frames);
    wchar_t umd_path[MAX_PATH] = L"";
    GetModuleFileNameW(GetModuleHandleW(L"osvgpu-wddm-umd.dll"), umd_path, MAX_PATH);
    printf("Umd=%ls\n", umd_path);
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    s.width = args.width;
    s.height = args.height;
    s.use_depth = args.use_depth;
    const int result = run(factory, window, args.pairs, args.frames, s);
    if (result != 2 && SUCCEEDED(s.device->GetDeviceRemovedReason()) &&
        FAILED(probe_d3d10_drain(s.device, 5000)))
        std::exit(finish("device drain", 2));
    factory->Release();
    if (s.swap) {
        s.swap->Release();
        s.swap = nullptr;
    }
    DestroyWindow(window);
    printf(result ? "FAIL\n" : "PASS\n");
    return finish("present cost", result);
}
