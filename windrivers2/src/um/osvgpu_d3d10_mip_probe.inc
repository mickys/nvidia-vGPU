// SPDX-License-Identifier: MIT
// Uses the caller's textured full-screen triangle and32x32 BGRA output.
static int run_mip_probe(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv)
{
    uint32_t data[11][1024];D3D10_SUBRESOURCE_DATA initial[11]={};
    uint32_t colors[11];
    for(UINT m=0;m<11;++m){
        colors[m]=0xff000000u|((m*16u)<<16)|((160u-m*8u)<<8)|(m*8u);
        for(UINT x=0;x<1024;++x)data[m][x]=colors[m];
        initial[m].pSysMem=data[m];initial[m].SysMemPitch=4096;
    }
    D3D10_TEXTURE2D_DESC desc={};desc.Width=1024;desc.Height=1;
    desc.MipLevels=11;desc.ArraySize=1;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count=1;desc.Usage=D3D10_USAGE_DEFAULT;desc.BindFlags=D3D10_BIND_SHADER_RESOURCE;
    ID3D10Texture2D *texture=nullptr,*copy=nullptr;
    CHECK(device->CreateTexture2D(&desc,initial,&texture));
    CHECK(device->CreateTexture2D(&desc,nullptr,&copy));
    device->CopyResource(copy,texture);CHECK(device->GetDeviceRemovedReason());
    ID3D10ShaderResourceView *full=nullptr,*narrow=nullptr;
    CHECK(device->CreateShaderResourceView(copy,nullptr,&full));
    D3D10_SHADER_RESOURCE_VIEW_DESC vd={};vd.Format=desc.Format;
    vd.ViewDimension=D3D10_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MostDetailedMip=4;vd.Texture2D.MipLevels=3;
    CHECK(device->CreateShaderResourceView(copy,&vd,&narrow));
    const float lods[]={0,1,5,10,4.5f,0,5};
    unsigned failures=0;
    for(UINT pass=0;pass<7;++pass){
        if(pass==6){
            uint32_t patch[8];for(UINT x=0;x<8;++x)patch[x]=0xff123456u;
            D3D10_BOX box={8,0,0,16,1,1};
            device->UpdateSubresource(copy,5,&box,patch,sizeof(patch),0);
            CHECK(device->GetDeviceRemovedReason());
        }
        D3D10_SAMPLER_DESC sd={};sd.AddressU=sd.AddressV=sd.AddressW=D3D10_TEXTURE_ADDRESS_CLAMP;
        sd.Filter=pass==4?D3D10_FILTER_MIN_MAG_POINT_MIP_LINEAR:D3D10_FILTER_MIN_MAG_MIP_POINT;
        sd.ComparisonFunc=D3D10_COMPARISON_NEVER;sd.MinLOD=sd.MaxLOD=lods[pass];
        ID3D10SamplerState *sampler=nullptr;CHECK(device->CreateSamplerState(&sd,&sampler));
        device->PSSetSamplers(5,1,&sampler);
        ID3D10ShaderResourceView *view=pass==5?narrow:full;device->PSSetShaderResources(3,1,&view);
        const FLOAT clear[4]={1,0,1,1};device->ClearRenderTargetView(rtv,clear);
        device->Draw(3,0);CHECK(device->GetDeviceRemovedReason());
        device->CopyResource(staging,target);CHECK(device->GetDeviceRemovedReason());
        D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
        UINT errors=0;
        for(UINT y=0;y<32;++y)for(UINT x=0;x<32;++x){
            uint32_t expected=colors[pass==5?4:(UINT)lods[pass]];
            if(pass==4)expected=0xff000000u|(72u<<16)|(124u<<8)|36u;
            if(pass==6 && x>=8 && x<16)expected=0xff123456u;
            uint32_t actual=((uint32_t *)((BYTE *)mapped.pData+y*mapped.RowPitch))[x];
            if(actual!=expected){if(errors<4)printf("Mip mismatch pass=%u x=%u y=%u got=%08x expected=%08x\n",pass,x,y,actual,expected);++errors;}
        }
        staging->Unmap(0);printf("Mip pass=%u lod=%g narrow=%u errors=%u\n",pass,lods[pass],pass==5,errors);
        if(errors)++failures;
        ID3D10SamplerState *empty=nullptr;device->PSSetSamplers(5,1,&empty);sampler->Release();
    }
    device->CopySubresourceRegion(staging,0,0,0,0,copy,5,nullptr);
    CHECK(device->GetDeviceRemovedReason());
    D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
    UINT errors=0;for(UINT x=0;x<32;++x){
        uint32_t expected=x>=8 && x<16?0xff123456u:colors[5];
        if(((uint32_t *)mapped.pData)[x]!=expected)++errors;
    }
    staging->Unmap(0);if(errors)++failures;
    printf("Mip subresource readback errors=%u; total failures=%u\n",errors,failures);
    ID3D10ShaderResourceView *empty=nullptr;device->PSSetShaderResources(3,1,&empty);
    narrow->Release();full->Release();copy->Release();texture->Release();
    return failures?1:0;
}
