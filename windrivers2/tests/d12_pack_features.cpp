#include "d12_pack.hpp"
static void test(Gpu &g) {
    const D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_12_0,D3D_FEATURE_LEVEL_12_1,D3D_FEATURE_LEVEL_12_2};
    D3D12_FEATURE_DATA_FEATURE_LEVELS data={5,levels,D3D_FEATURE_LEVEL_11_0};
    CHECK_HR(g.device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS,&data,sizeof(data)));
    for(auto level:levels) {
        ComPtr<ID3D12Device> dev;
        bool setup_failed=false;
        HRESULT hr=probe_d3d12_create(PROBE_OURS,level,dev.GetAddressOf(),&setup_failed);
        printf("create minimum=%04x highest=%04x hr=%08lx\n",level,data.MaxSupportedFeatureLevel,(DWORD)hr);
        REQUIRE(!setup_failed && SUCCEEDED(hr)==(level<=data.MaxSupportedFeatureLevel));
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS options={};
    CHECK_HR(g.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS,&options,sizeof(options)));
    printf("bindingTier=%d heapTier=%d tiledTier=%d doublePrecision=%d\n",options.ResourceBindingTier,
           options.ResourceHeapTier,options.TiledResourcesTier,options.DoublePrecisionFloatShaderOps);
    for(UINT node=0;node<g.device->GetNodeCount();++node) {
        D3D12_FEATURE_DATA_ARCHITECTURE a={}; a.NodeIndex=node;
        CHECK_HR(g.device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE,&a,sizeof(a)));
        printf("node=%u UMA=%d coherentUMA=%d tileBased=%d\n",node,a.UMA,a.CacheCoherentUMA,a.TileBasedRenderer);
        REQUIRE(!a.CacheCoherentUMA || a.UMA);
    }
    const DXGI_FORMAT formats[]={DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT,
        DXGI_FORMAT_D24_UNORM_S8_UINT,DXGI_FORMAT_D32_FLOAT,DXGI_FORMAT_R32_UINT,DXGI_FORMAT_NV12};
    for(auto format:formats) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT f={}; f.Format=format;
        CHECK_HR(g.device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&f,sizeof(f)));
        printf("format=%d support1=%08x support2=%08x\n",format,(UINT)f.Support1,(UINT)f.Support2);
    }
    g.commands(); g.copy_pixels(1,0xff123456);
}
int main(){return run("d12-pack-features",test);}
