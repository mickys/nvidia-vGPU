// SPDX-License-Identifier: MIT
// Uniform BGRA source: logical RGBA=(64,128,192,128)/255.
static unsigned run_blend_probe(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv)
{
    struct Case {const char *name;BOOL enable;D3D10_BLEND src,dst;
        D3D10_BLEND_OP op;D3D10_BLEND asrc,adst;D3D10_BLEND_OP aop;UINT mask;};
    const Case cases[]={
        {"disabled",FALSE,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,15},
        {"premultiplied",TRUE,D3D10_BLEND_ONE,D3D10_BLEND_INV_SRC_ALPHA,D3D10_BLEND_OP_ADD,D3D10_BLEND_ONE,D3D10_BLEND_INV_SRC_ALPHA,D3D10_BLEND_OP_ADD,15},
        {"straight",TRUE,D3D10_BLEND_SRC_ALPHA,D3D10_BLEND_INV_SRC_ALPHA,D3D10_BLEND_OP_ADD,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,15},
        {"add",TRUE,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_ADD,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_ADD,15},
        {"subtract",TRUE,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_SUBTRACT,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_REV_SUBTRACT,15},
        {"reverse",TRUE,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_REV_SUBTRACT,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_SUBTRACT,15},
        {"min",TRUE,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_MIN,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_MIN,15},
        {"max",TRUE,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_MAX,D3D10_BLEND_ONE,D3D10_BLEND_ONE,D3D10_BLEND_OP_MAX,15},
        {"constant",TRUE,D3D10_BLEND_BLEND_FACTOR,D3D10_BLEND_INV_BLEND_FACTOR,D3D10_BLEND_OP_ADD,D3D10_BLEND_BLEND_FACTOR,D3D10_BLEND_INV_BLEND_FACTOR,D3D10_BLEND_OP_ADD,15},
        {"green-alpha",TRUE,D3D10_BLEND_ONE,D3D10_BLEND_INV_SRC_ALPHA,D3D10_BLEND_OP_ADD,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,10},
        {"zero-mask",FALSE,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,0},
        {"disabled-again",FALSE,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,D3D10_BLEND_ONE,D3D10_BLEND_ZERO,D3D10_BLEND_OP_ADD,15}};
    const FLOAT constant[4]={.25f,.5f,.75f,.125f},clear[4]={.2f,.4f,.6f,.8f};
    const float source[4]={64/255.f,128/255.f,192/255.f,128/255.f};
    unsigned failures=0;
    for(const Case &c:cases){
        D3D10_BLEND_DESC bd={};bd.BlendEnable[0]=c.enable;bd.SrcBlend=c.src;bd.DestBlend=c.dst;
        bd.BlendOp=c.op;bd.SrcBlendAlpha=c.asrc;bd.DestBlendAlpha=c.adst;bd.BlendOpAlpha=c.aop;
        bd.RenderTargetWriteMask[0]=(UINT8)c.mask;
        ID3D10BlendState *state=nullptr;CHECK(device->CreateBlendState(&bd,&state));
        device->OMSetBlendState(state,constant,0xffffffffu);
        device->ClearRenderTargetView(rtv,clear);device->Draw(3,0);
        CHECK(device->GetDeviceRemovedReason());device->CopyResource(staging,target);
        D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
        unsigned expected[4];
        for(unsigned k=0;k<4;++k){
            auto factor=[&](D3D10_BLEND f)->float{
                switch(f){case D3D10_BLEND_ZERO:return 0;case D3D10_BLEND_ONE:return 1;
                case D3D10_BLEND_SRC_ALPHA:return source[3];case D3D10_BLEND_INV_SRC_ALPHA:return 1-source[3];
                case D3D10_BLEND_BLEND_FACTOR:return constant[k];case D3D10_BLEND_INV_BLEND_FACTOR:return 1-constant[k];
                default:return -100;}};
            float s=source[k],d=clear[k],value=s;
            if(c.enable){
                D3D10_BLEND_OP op=k==3?c.aop:c.op;
                float a=s*factor(k==3?c.asrc:c.src),b=d*factor(k==3?c.adst:c.dst);
                switch(op){case D3D10_BLEND_OP_ADD:value=a+b;break;case D3D10_BLEND_OP_SUBTRACT:value=a-b;break;
                case D3D10_BLEND_OP_REV_SUBTRACT:value=b-a;break;case D3D10_BLEND_OP_MIN:value=s<d?s:d;break;
                case D3D10_BLEND_OP_MAX:value=s>d?s:d;break;default:value=-100;}
            }
            if(!(c.mask&(1u<<k)))value=d;
            if(value<0)value=0;if(value>1)value=1;expected[k]=(unsigned)(value*255+.5f);
        }
        unsigned errors=0;uint32_t first=*(uint32_t *)mapped.pData;
        for(UINT y=0;y<32;++y)for(UINT x=0;x<32;++x){
            uint32_t pixel=((uint32_t *)((BYTE *)mapped.pData+y*mapped.RowPitch))[x];
            const unsigned shifts[4]={16,8,0,24};bool bad=false;
            for(unsigned k=0;k<4;++k){int delta=(int)((pixel>>shifts[k])&255)-(int)expected[k];if(delta < -1 || delta > 1)bad=true;}
            if(bad)++errors;
        }
        staging->Unmap(0);printf("Blend %s pixels=1024 errors=%u first=%08x expected RGBA=%u,%u,%u,%u\n",c.name,errors,first,expected[0],expected[1],expected[2],expected[3]);
        if(errors)++failures;device->OMSetBlendState(nullptr,nullptr,0xffffffffu);state->Release();
    }
    printf("Blend cases=12 failures=%u\n",failures);return failures;
}
