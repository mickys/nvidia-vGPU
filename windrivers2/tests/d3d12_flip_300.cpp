// SPDX-License-Identifier: MIT
#include <windows.h>
#include <dxgi1_4.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cwchar>
using Microsoft::WRL::ComPtr;

struct Failure { const char *call; HRESULT status; };
static void check(HRESULT status, const char *call)
{
    if (FAILED(status))
        throw Failure{call, status};
}

struct Window {
    HWND handle;
    ~Window() { DestroyWindow(handle); }
};
struct Event {
    HANDLE handle;
    ~Event() { CloseHandle(handle); }
};
struct Swap {
    ComPtr<IDXGISwapChain3> chain;
    bool fullscreen = false;
    ~Swap()
    {
        if (fullscreen)
            chain->SetFullscreenState(FALSE, nullptr);
    }
};
struct Stats {
    unsigned presented = 0;
    unsigned errors = 0;
    unsigned occluded = 0;
    LARGE_INTEGER start{}, end{}, frequency{};
};

static void wait_fence(ID3D12Fence *fence, UINT64 value, HANDLE event)
{
    check(fence->SetEventOnCompletion(value, event), "SetEventOnCompletion");
    const DWORD result = WaitForSingleObject(event, 5000);
    if (result != WAIT_OBJECT_0)
        throw Failure{"WaitForSingleObject", HRESULT_FROM_WIN32(
            result == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError())};
    if (fence->GetCompletedValue() == UINT64_MAX)
        throw Failure{"GetCompletedValue", DXGI_ERROR_DEVICE_REMOVED};
}

static void probe(UINT count, UINT sync, DXGI_SWAP_EFFECT effect, bool fullscreen, Stats &stats)
{
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = DefWindowProcW;
    cls.lpszClassName = L"OSvGPU D3D12 Flip 300";
    if (!RegisterClassW(&cls))
        throw Failure{"RegisterClassW", HRESULT_FROM_WIN32(GetLastError())};
    Window window{CreateWindowW(cls.lpszClassName, cls.lpszClassName, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, 688, 560, nullptr, nullptr, instance, nullptr)};
    if (!window.handle)
        throw Failure{"CreateWindowW", HRESULT_FROM_WIN32(GetLastError())};

    ComPtr<IDXGIFactory4> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        check(adapter->GetDesc1(&desc), "GetDesc1");
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && std::wcsstr(desc.Description, L"Open Source vGPU"))
            break;
        adapter.Reset();
    }
    if (!adapter)
        throw Failure{"Find Open Source vGPU adapter", DXGI_ERROR_NOT_FOUND};
    ComPtr<ID3D12Device> device;
    check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");
    ComPtr<ID3D12CommandQueue> direct, copy;
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&direct)), "CreateCommandQueue direct");
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&copy)), "CreateCommandQueue copy");
    ComPtr<ID3D12Fence> fence;
    check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
    Event event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    if (!event.handle)
        throw Failure{"CreateEventW", HRESULT_FROM_WIN32(GetLastError())};
    check(copy->Signal(fence.Get(), 1), "Copy queue Signal");
    check(direct->Wait(fence.Get(), 1), "Direct queue Wait");
    check(direct->Signal(fence.Get(), 2), "Direct queue Signal");
    wait_fence(fence.Get(), 2, event.handle);

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = 640;
    desc.Height = 480;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = count;
    desc.SwapEffect = effect;
    desc.Flags = fullscreen ? DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH : 0;
    ComPtr<IDXGISwapChain1> swap1;
    check(factory->CreateSwapChainForHwnd(direct.Get(), window.handle, &desc, nullptr, nullptr, &swap1),
        "CreateSwapChainForHwnd");
    check(factory->MakeWindowAssociation(window.handle, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
    Swap swap;
    check(swap1.As(&swap.chain), "QueryInterface IDXGISwapChain3");

    ComPtr<ID3D12DescriptorHeap> rtv;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = count;
    check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv)), "CreateDescriptorHeap RTV");
    std::array<ComPtr<ID3D12Resource>, 3> buffers;
    const auto cpu_start = rtv->GetCPUDescriptorHandleForHeapStart();
    const UINT stride = device->GetDescriptorHandleIncrementSize(heap_desc.Type);
    auto acquire_buffers = [&] {
        for (UINT i = 0; i < count; ++i) {
            check(swap.chain->GetBuffer(i, IID_PPV_ARGS(&buffers[i])), "GetBuffer");
            const D3D12_CPU_DESCRIPTOR_HANDLE view{cpu_start.ptr + SIZE_T(i) * stride};
            device->CreateRenderTargetView(buffers[i].Get(), nullptr, view);
        }
    };
    auto resize = [&](UINT width, UINT height) {
        for (auto &buffer : buffers)
            buffer.Reset();
        check(swap.chain->ResizeBuffers(count, width, height, desc.Format, desc.Flags), "ResizeBuffers");
        acquire_buffers();
    };
    if (fullscreen) {
        check(swap.chain->SetFullscreenState(TRUE, nullptr), "SetFullscreenState TRUE");
        swap.fullscreen = true;
        resize(0, 0);
    } else {
        acquire_buffers();
    }

    ComPtr<ID3D12CommandAllocator> allocator;
    check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)),
        "CreateCommandAllocator");
    ComPtr<ID3D12GraphicsCommandList> list;
    check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
        IID_PPV_ARGS(&list)), "CreateCommandList");
    check(list->Close(), "Close initial list");
    UINT64 fence_value = 2;
    QueryPerformanceFrequency(&stats.frequency);
    QueryPerformanceCounter(&stats.start);
    for (unsigned frame = 0; frame < 300; ++frame) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (frame == 150) {
            if (swap.fullscreen) {
                check(swap.chain->SetFullscreenState(FALSE, nullptr), "SetFullscreenState FALSE");
                swap.fullscreen = false;
            }
            resize(800, 600);
        }
        const UINT index = swap.chain->GetCurrentBackBufferIndex();
        if (index >= count)
            throw Failure{"GetCurrentBackBufferIndex range", E_UNEXPECTED};
        check(allocator->Reset(), "Reset allocator");
        check(list->Reset(allocator.Get(), nullptr), "Reset list");
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {buffers[index].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &barrier);
        const D3D12_CPU_DESCRIPTOR_HANDLE view{cpu_start.ptr + SIZE_T(index) * stride};
        const FLOAT color[4] = {float(frame & 1), 0.25f, float(!(frame & 1)), 1.0f};
        list->ClearRenderTargetView(view, color, 0, nullptr);
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &barrier);
        check(list->Close(), "Close frame list");
        ID3D12CommandList *submit[] = {list.Get()};
        direct->ExecuteCommandLists(1, submit);
        const HRESULT result = swap.chain->Present(sync, 0);
        if (FAILED(result)) {
            ++stats.errors;
            printf("PRESENT_ERROR frame=%u index=%u hr=0x%08lx\n", frame, index, static_cast<unsigned long>(result));
            check(result, "Present");
        }
        ++stats.presented;
        if (result == DXGI_STATUS_OCCLUDED)
            ++stats.occluded;
        else if (swap.chain->GetCurrentBackBufferIndex() != (index + 1) % count)
            throw Failure{"GetCurrentBackBufferIndex advance", E_UNEXPECTED};
        check(direct->Signal(fence.Get(), ++fence_value), "Signal frame fence");
        wait_fence(fence.Get(), fence_value, event.handle);
    }
}

int main(int argc, char **argv)
{
    UINT buffers = 2, sync = 1;
    DXGI_SWAP_EFFECT effect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    bool fullscreen = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--buffers=3")) buffers = 3;
        else if (!strcmp(argv[i], "--buffers=2")) buffers = 2;
        else if (!strcmp(argv[i], "--sync=0")) sync = 0;
        else if (!strcmp(argv[i], "--sync=1")) sync = 1;
        else if (!strcmp(argv[i], "--sequential")) effect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        else if (!strcmp(argv[i], "--fullscreen")) fullscreen = true;
        else {
            puts("usage: d3d12_flip_300 [--buffers=2|--buffers=3] [--sync=0|--sync=1] [--sequential] [--fullscreen]");
            return 2;
        }
    }
    Stats stats;
    bool passed = false;
    try {
        probe(buffers, sync, effect, fullscreen, stats);
        passed = stats.presented == 300 && !stats.errors && !stats.occluded;
    } catch (const Failure &failure) {
        printf("FAIL %s hr=0x%08lx\n", failure.call, static_cast<unsigned long>(failure.status));
    }
    QueryPerformanceCounter(&stats.end);
    const double seconds = stats.frequency.QuadPart ?
        double(stats.end.QuadPart - stats.start.QuadPart) / double(stats.frequency.QuadPart) : 0;
    printf("RESULT flip300 %s presented=%u fps=%.2f present_errors=%u occluded=%u buffers=%u sync=%u\n",
        passed ? "PASS" : "FAIL", stats.presented, seconds > 0 ? stats.presented / seconds : 0,
        stats.errors, stats.occluded, buffers, sync);
    return passed ? 0 : 1;
}
