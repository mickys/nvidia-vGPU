#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;

static constexpr DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
static constexpr UINT old_width = 192, old_height = 192;
static constexpr UINT new_width = 184, new_height = 160;

static bool expect(const char *phase, HRESULT actual, HRESULT expected = S_OK)
{
    printf("%s hr=0x%08lx expected=0x%08lx\n", phase,
        static_cast<unsigned long>(actual), static_cast<unsigned long>(expected));
    return actual == expected;
}

static bool frame(ID3D11Device *device, ID3D11DeviceContext *context,
    IDXGISwapChain *swap, UINT width, UINT height, bool red,
    ComPtr<ID3D11Texture2D> &buffer, ComPtr<ID3D11RenderTargetView> &rtv)
{
    if (!expect("GetBuffer", swap->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
        !expect("CreateRenderTargetView", device->CreateRenderTargetView(buffer.Get(), nullptr, &rtv)))
        return false;

    D3D11_TEXTURE2D_DESC desc = {};
    buffer->GetDesc(&desc);
    printf("Buffer width=%u height=%u format=%u\n", desc.Width, desc.Height, desc.Format);
    if (desc.Width != width || desc.Height != height || desc.Format != format ||
        desc.SampleDesc.Count != 1)
        return false;

    ID3D11RenderTargetView *target = rtv.Get();
    context->OMSetRenderTargets(1, &target, nullptr);
    const float color[] = {red ? 1.0f : 0.0f, 0.0f, red ? 0.0f : 1.0f, 1.0f};
    context->ClearRenderTargetView(target, color);

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (!expect("CreateStaging", device->CreateTexture2D(&desc, nullptr, &staging)))
        return false;
    context->CopyResource(staging.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (!expect("Map", context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    const unsigned char bgra[] = {red ? (unsigned char)0 : (unsigned char)255, 0,
        red ? (unsigned char)255 : (unsigned char)0, 255};
    UINT matches = 0;
    if (mapped.RowPitch >= width * sizeof(bgra)) {
        for (UINT y = 0; y < height; ++y) {
            const auto *row = static_cast<const unsigned char *>(mapped.pData) + y * mapped.RowPitch;
            for (UINT x = 0; x < width; ++x)
                matches += memcmp(row + x * sizeof(bgra), bgra, sizeof(bgra)) == 0;
        }
    }
    context->Unmap(staging.Get(), 0);
    printf("Readback color=%s matches=%u/%u row_pitch=%u\n",
        red ? "red" : "blue", matches, width * height, mapped.RowPitch);
    return matches == width * height && expect("Present", swap->Present(0, 0)) &&
        expect("DeviceStatus", device->GetDeviceRemovedReason());
}

static bool client_size(HWND window, UINT width, UINT height)
{
    RECT bounds = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    if (!AdjustWindowRect(&bounds, WS_OVERLAPPEDWINDOW, FALSE) ||
        !SetWindowPos(window, nullptr, 0, 0, bounds.right - bounds.left,
            bounds.bottom - bounds.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
        return false;
    MSG message;
    while (PeekMessageW(&message, window, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    RECT actual = {};
    return GetClientRect(window, &actual) && actual.right == static_cast<LONG>(width) &&
        actual.bottom == static_cast<LONG>(height);
}

static bool run(HWND window, IDXGIAdapter *adapter, D3D_DRIVER_TYPE type, bool control)
{
    DXGI_SWAP_CHAIN_DESC desc = {};
    desc.BufferDesc.Width = old_width;
    desc.BufferDesc.Height = old_height;
    desc.BufferDesc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BufferCount = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap;
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_10_0;
    D3D_FEATURE_LEVEL actual = {};
    if (!expect("CreateDeviceAndSwapChain", D3D11CreateDeviceAndSwapChain(adapter, type,
            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &requested, 1, D3D11_SDK_VERSION,
            &desc, &swap, &device, &actual, &context)))
        return false;

    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> created;
    DXGI_ADAPTER_DESC identity = {};
    if (!expect("QueryDxgiDevice", device.As(&dxgi)) ||
        !expect("GetCreatedAdapter", dxgi->GetAdapter(&created)) ||
        !expect("GetCreatedAdapterDesc", created->GetDesc(&identity)))
        return false;
    printf("Adapter=\"%ls\" pci=%04x:%04x luid=%08lx:%08lx FL=%04x\n",
        identity.Description, identity.VendorId, identity.DeviceId,
        static_cast<unsigned long>(identity.AdapterLuid.HighPart),
        static_cast<unsigned long>(identity.AdapterLuid.LowPart), actual);
    if (adapter) {
        DXGI_ADAPTER_DESC selected = {};
        if (!expect("GetSelectedAdapterDesc", adapter->GetDesc(&selected)) ||
            selected.AdapterLuid.HighPart != identity.AdapterLuid.HighPart ||
            selected.AdapterLuid.LowPart != identity.AdapterLuid.LowPart)
            return false;
    }
    WCHAR path[MAX_PATH] = {};
    HMODULE umd = GetModuleHandleW(L"osvgpu-wddm-umd.dll");
    if (umd && GetModuleFileNameW(umd, path, MAX_PATH))
        printf("LoadedUmdPath=%ls\n", path);
    else
        puts("LoadedUmdPath=<absent>");

    ComPtr<ID3D11Texture2D> buffer;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (!frame(device.Get(), context.Get(), swap.Get(), old_width, old_height, true, buffer, rtv))
        return false;

    // Hold the explicit RTV and texture across the resize, independent of OM state.
    if (!client_size(window, new_width, new_height)) {
        puts("Failed to set new client size");
        return false;
    }
    if (!control) {
        if (!expect("ResizeBuffers(held)", swap->ResizeBuffers(0, new_width, new_height,
                DXGI_FORMAT_UNKNOWN, 0), DXGI_ERROR_INVALID_CALL))
            return false;
        DXGI_SWAP_CHAIN_DESC retained = {};
        if (!expect("GetDesc(after rejection)", swap->GetDesc(&retained)) ||
            retained.BufferDesc.Width != old_width || retained.BufferDesc.Height != old_height)
            return false;
        puts("Rejected resize preserved the old swap-chain dimensions");
    }

    context->ClearState();
    rtv.Reset();
    buffer.Reset();
    context->Flush();
    if (!expect("ResizeBuffers(released)", swap->ResizeBuffers(0, new_width, new_height,
            DXGI_FORMAT_UNKNOWN, 0)))
        return false;

    const bool read = frame(device.Get(), context.Get(), swap.Get(), new_width, new_height,
        false, buffer, rtv);
    context->ClearState();
    rtv.Reset();
    buffer.Reset();
    context->Flush();
    return read;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    ComPtr<IDXGIAdapter> adapter;
    D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_WARP;
    bool control = false;
    if (argc >= 2 && strcmp(argv[1], "--adapter") == 0 && (argc == 3 || argc == 4)) {
        char *end = nullptr;
        const unsigned long index = strtoul(argv[2], &end, 10);
        if (*argv[2] == '\0' || *end || argv[2][0] < '0' || argv[2][0] > '9' ||
            index >= UINT_MAX)
            return 2;
        ComPtr<IDXGIFactory> factory;
        if (!expect("CreateDXGIFactory", CreateDXGIFactory(IID_PPV_ARGS(&factory))) ||
            !expect("EnumAdapters", factory->EnumAdapters(static_cast<UINT>(index), &adapter)))
            return 1;
        type = D3D_DRIVER_TYPE_UNKNOWN;
    } else if (argc == 2 || argc == 3) {
        if (strcmp(argv[1], "--wine-software") == 0)
            type = D3D_DRIVER_TYPE_HARDWARE;
        else if (strcmp(argv[1], "--warp") != 0)
            return 2;
    } else {
        puts("Usage: probe {--warp | --wine-software | --adapter INDEX} [--released-only]");
        return 2;
    }
    const int required = type == D3D_DRIVER_TYPE_UNKNOWN ? 3 : 2;
    if (argc > required) {
        if (strcmp(argv[required], "--released-only") != 0)
            return 2;
        control = true;
    }
    printf("DriverType=%u ReleasedOnly=%u\n", type, control);

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = DefWindowProcW;
    klass.hInstance = instance;
    klass.lpszClassName = L"OSVGPUResizeLifetime";
    if (!RegisterClassW(&klass))
        return 1;
    HWND window = CreateWindowW(klass.lpszClassName, L"DXGI ResizeBuffers lifetime",
        WS_OVERLAPPEDWINDOW, 40, 40, 320, 320, nullptr, nullptr, instance, nullptr);
    if (!window)
        return 1;
    ShowWindow(window, SW_SHOW);
    bool pass = client_size(window, old_width, old_height);
    if (pass)
        pass = run(window, adapter.Get(), type, control);
    else
        puts("Failed to set initial client size");
    DestroyWindow(window);
    printf("Result=%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
