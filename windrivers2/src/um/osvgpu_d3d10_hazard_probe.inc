// SPDX-License-Identifier: MIT
static unsigned run_hazard_probe(ID3D10Device *device,ID3D10Texture2D *source,
    ID3D10ShaderResourceView *srv,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv)
{
    ID3D10RenderTargetView *source_rtv=nullptr;
    CHECK(device->CreateRenderTargetView(source,nullptr,&source_rtv));
    const FLOAT colors[3][4]={{1,0,0,1},{0,1,0,1},{0,0,1,1}};
    const uint32_t expected[3]={0xffff0000u,0xff00ff00u,0xff0000ffu};
    unsigned failures=0;
    for(UINT pass=0;pass<3;++pass){
        ID3D10ShaderResourceView *empty=nullptr;
        device->PSSetShaderResources(3,1,&empty);
        device->OMSetRenderTargets(1,&source_rtv,nullptr);
        device->ClearRenderTargetView(source_rtv,colors[pass]);
        device->OMSetRenderTargets(1,&rtv,nullptr);
        device->PSSetShaderResources(3,1,&srv); // Runtime output-to-input hazard.
        const FLOAT clear[4]={1,0,1,1};device->ClearRenderTargetView(rtv,clear);
        device->Draw(3,0);CHECK(device->GetDeviceRemovedReason());
        device->CopyResource(staging,target);
        D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
        UINT errors=0;uint32_t first=*(uint32_t *)mapped.pData;
        for(UINT y=0;y<32;++y)for(UINT x=0;x<32;++x)
            if(((uint32_t *)((BYTE *)mapped.pData+y*mapped.RowPitch))[x]!=expected[pass])++errors;
        staging->Unmap(0);
        printf("Hazard pass=%u pixels=1024 errors=%u first=%08x expected=%08x\n",pass,errors,first,expected[pass]);
        if(errors)++failures;
    }
    source_rtv->Release();printf("Hazard cases=3 failures=%u\n",failures);return failures;
}
