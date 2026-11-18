// SPDX-License-Identifier: MIT
// DWM's float2 + signed-short2 interleaved layout, including signed extrema.
static int sint16_reference(ID3D10Device *d,ID3DBlob *vs_code,
    ID3D10RenderTargetView *rtv,ID3D10Texture2D *target,ID3D10Texture2D *staging)
{
    struct Vertex {float x,y;short a,b;};
    static_assert(sizeof(Vertex)==12 && sizeof(short)==2);
    Vertex vertices[6]={};
    D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(vertices);bd.Usage=D3D10_USAGE_DEFAULT;
    bd.BindFlags=D3D10_BIND_VERTEX_BUFFER;
    ID3D10Buffer *vb=nullptr;CHECK(d->CreateBuffer(&bd,nullptr,&vb));
    const D3D10_INPUT_ELEMENT_DESC elements[]={
        {"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D10_INPUT_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R16G16_SINT,0,8,D3D10_INPUT_PER_VERTEX_DATA,0}};
    ID3D10InputLayout *layout=nullptr;
    CHECK(d->CreateInputLayout(elements,2,vs_code->GetBufferPointer(),vs_code->GetBufferSize(),&layout));
    d->IASetInputLayout(layout);UINT stride=12,offset=12;
    d->IASetVertexBuffers(0,1,&vb,&stride,&offset);
    const short values[][2]={{-32768,32767},{-1,0},{12345,-23456}};
    const float positions[3][2]={{-1,-1},{-1,3},{3,-1}};
    for(UINT pass=0;pass<3;++pass){
        memset(vertices,0,sizeof(vertices));
        for(UINT v=0;v<3;++v)vertices[3+v]={positions[v][0],positions[v][1],values[pass][0],values[pass][1]};
        d->UpdateSubresource(vb,0,nullptr,vertices,0,0);
        const FLOAT clear[4]={1,0,1,1};d->ClearRenderTargetView(rtv,clear);
        d->Draw(3,2);CHECK(d->GetDeviceRemovedReason());d->CopyResource(staging,target);
        D3D10_MAPPED_TEXTURE2D map={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
        BYTE pixels[16];memcpy(pixels,map.pData,sizeof(pixels));staging->Unmap(0);
        unsigned expected[4]={
            (unsigned)(((int)values[pass][0]+32768)*255.0/65535.0+.5),
            (unsigned)(((int)values[pass][1]+32768)*255.0/65535.0+.5),
            values[pass][0]<0?255u:0u,values[pass][1]<0?255u:0u};
        UINT errors=0;
        for(UINT i=0;i<4;++i)for(UINT c=0;c<4;++c){
            int delta=(int)pixels[i*4+c]-(int)expected[c];
            if(delta < -1 || delta > 1 || (c>=2 && delta))++errors;
        }
        printf("SINT16 pass=%u values=%d,%d first=2 bindOffset=12 stride=12 firstPixel=%u,%u,%u,%u errors=%u\n",
            pass,(int)values[pass][0],(int)values[pass][1],pixels[0],pixels[1],pixels[2],pixels[3],errors);
        if(errors)return 2;
    }
    d->IASetInputLayout(nullptr);ID3D10Buffer *empty=nullptr;offset=0;
    d->IASetVertexBuffers(0,1,&empty,&stride,&offset);layout->Release();vb->Release();
    printf("SINT16 cases=3 passed\n");return 0;
}
