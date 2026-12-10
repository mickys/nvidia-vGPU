// SPDX-License-Identifier: MIT
#include "d3d12_path_probe.h"
#include <dxgi1_4.h>

#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    std::printf("%s failed %08lx\n", #call, (unsigned long)hr); return hr; } } while (0)

static bool desktop_pixel(HWND window, COLORREF expected)
{
    POINT point{12, 12};
    if (!ClientToScreen(window, &point)) return false;
    HDC screen = GetDC(nullptr);
    HDC capture = CreateCompatibleDC(screen);
    HBITMAP image = CreateCompatibleBitmap(screen, 1, 1);
    HGDIOBJ old = image && capture ? SelectObject(capture, image) : nullptr;
    COLORREF actual = CLR_INVALID;
    for (unsigned attempt = 0; old && attempt < 120; ++attempt) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&msg);
        if (BitBlt(capture, 0, 0, 1, 1, screen, point.x, point.y, SRCCOPY | CAPTUREBLT))
            actual = GetPixel(capture, 0, 0);
        if (actual == expected) break;
        Sleep(16);
    }
    if (old) SelectObject(capture, old);
    DeleteObject(image);
    DeleteDC(capture);
    ReleaseDC(nullptr, screen);
    std::printf("desktop pixel %06lx expected %06lx\n", actual, expected);
    return actual == expected;
}

static HRESULT check(ID3D12Device *dev)
{
    struct Window {
        HWND handle = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"D3D12 present",
            WS_POPUP | WS_VISIBLE, 60, 60, 96, 96, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~Window() { if (handle) DestroyWindow(handle); }
    } window;
    if (!window.handle) return E_FAIL;
    D3D12_COMMAND_QUEUE_DESC qd{};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    CHECK(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)));
    CHECK(dev->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&allocator)));
    CHECK(dev->CreateCommandList(0, qd.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGISwapChain1> base;
    ComPtr<IDXGISwapChain3> swap;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = 96;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferCount = 2;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    CHECK(factory->CreateSwapChainForHwnd(queue.Get(), window.handle, &desc, nullptr, nullptr, &base));
    CHECK(base.As(&swap));
    CHECK(swap->SetMaximumFrameLatency(1));
    struct Waitable {
        HANDLE handle;
        ~Waitable() { if (handle) CloseHandle(handle); }
    } latency{swap->GetFrameLatencyWaitableObject()};
    if (!latency.handle) return E_FAIL;
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = 1;
    ComPtr<ID3D12DescriptorHeap> heap;
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)));
    const COLORREF pixels[] = {RGB(255,0,0),RGB(0,255,0),RGB(0,0,255),RGB(255,255,0)};
    for (UINT frame = 0; frame < 4; ++frame) {
        if (frame) {
            CHECK(allocator->Reset());
            CHECK(list->Reset(allocator.Get(), nullptr));
        }
        if (frame == 2) CHECK(swap->ResizeBuffers(2, 64, 64, desc.Format, desc.Flags));
        if (WaitForSingleObject(latency.handle, 5000) != WAIT_OBJECT_0) return E_FAIL;
        UINT index = swap->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> target;
        CHECK(swap->GetBuffer(index, IID_PPV_ARGS(&target)));
        const auto view = heap->GetCPUDescriptorHandleForHeapStart();
        dev->CreateRenderTargetView(target.Get(), nullptr, view);
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &b);
        const FLOAT color[] = {GetRValue(pixels[frame])/255.f, GetGValue(pixels[frame])/255.f,
            GetBValue(pixels[frame])/255.f, 1};
        list->ClearRenderTargetView(view, color, 0, nullptr);
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &b);
        CHECK(list->Close());
        ID3D12CommandList *submitted = list.Get();
        queue->ExecuteCommandLists(1, &submitted);
        if (swap->Present(1, 0) != S_OK) return E_FAIL;
        CHECK(probe_d3d12_drain(queue.Get(), fence.Get(), frame + 1, 5000));
        if (index == swap->GetCurrentBackBufferIndex() || !desktop_pixel(window.handle, pixels[frame]))
            return E_FAIL;
    }
    return S_OK;
}
int main(int argc, char **argv) { return run_probe(argc, argv, "d3d12 desktop present", check); }
