#include "d12_pack.hpp"
static void test(Gpu &g) {
    g.commands();
    HWND window=CreateWindowA("STATIC","D3D12 flip",WS_POPUP|WS_VISIBLE,0,0,32,32,nullptr,nullptr,GetModuleHandleA(nullptr),nullptr);
    REQUIRE(window);
    ComPtr<IDXGIFactory4> factory;
    CHECK_HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    DXGI_SWAP_CHAIN_DESC1 desc={};
    desc.Width=desc.Height=32; desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count=1;
    desc.BufferCount=2; desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> base;
    CHECK_HR(factory->CreateSwapChainForHwnd(g.queue.Get(),window,&desc,nullptr,nullptr,&base));
    ComPtr<IDXGISwapChain3> swap;
    CHECK_HR(base.As(&swap));
    UINT first=swap->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> back;
    CHECK_HR(swap->GetBuffer(first,IID_PPV_ARGS(&back)));
    g.barrier(back.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET);
    g.clear_readback(back.Get(),D3D12_RESOURCE_STATE_PRESENT);
    HRESULT presented=swap->Present(1,0);
    REQUIRE(presented==S_OK);
    g.drain();
    REQUIRE(swap->GetCurrentBackBufferIndex()!=first);
    back.Reset(); swap.Reset(); base.Reset(); DestroyWindow(window);
}
int main(){return run("d12-pack-flip",test);}
