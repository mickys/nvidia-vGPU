#include "d12_pack.hpp"
static void test(Gpu &g) {
    g.commands();
    D3D12_RESOURCE_DESC desc={};
    desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width=13; desc.Height=7;
    desc.DepthOrArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    auto target=g.resource(D3D12_HEAP_TYPE_DEFAULT,desc,D3D12_RESOURCE_STATE_RENDER_TARGET);
    g.clear_readback(target.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE);
}
int main(){return run("d12-pack-clear",test);}
