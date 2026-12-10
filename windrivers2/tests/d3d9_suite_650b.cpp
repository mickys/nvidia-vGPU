// SPDX-License-Identifier: MIT
#include "native_harness/d3d.h"
#include "d3d9_suite_650b_shaders.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

enum Case {
    ClearColor, ClearRect, ClearDepth, ClearStencil, Triangle, Point, Linear, Modulate,
    Add, BlendOver, BlendAdd, BlendDest, AlphaPass, AlphaReject, ZWrite, ZReadOnly,
    Scissor, Viewport, BaseVertex, Shader, Stretch, Readback, Reset, Present, DeviceState, Cascade, Streams, Instances, Fog, Bias, Slope, Volume, Gamma, Event, Interval, Math, Caps91, VolumeLinear, Count
};
static const char *const names[]={
    "clear-colour","clear-rect","clear-depth","clear-stencil","fixed-triangle",
    "texture-point","texture-linear","two-stage-modulate","two-stage-add","blend-source-over",
    "blend-add","blend-destcolour","alpha-test-pass","alpha-test-reject","z-write","z-readonly",
    "scissor","viewport","indexed-base-vertex","vs2-ps2","stretch-rect","get-render-target-data",
    "reset-resize","present-ex-three","device-state","eight-stage-add","stream-offsets","instance-divisor-two",
    "vertex-fog-specular","constant-depth-bias","slope-depth-bias","l8-volume-last-slice","fullscreen-gamma","event-completion","present-interval-one","ps2-matrix-logic","required-caps","l8-volume-linear"
};
static_assert(sizeof(names)/sizeof(*names)==Count);
constexpr DWORD black=0xff000000, red=0xffff0000, green=0xff00ff00, blue=0xff0000ff;
constexpr DWORD texels[]={0xff000000,0xffc00000,0xff00c000,0xffc0c000};

struct Report { char text[512]; };
static Report *report;
struct Failure {};
static void step(const char *what) { std::snprintf(report->text,sizeof(report->text),"%s",what); }
static void check(HRESULT hr,const char *op) {
    if (FAILED(hr)) {
        std::snprintf(report->text,sizeof(report->text),"%s hr=0x%08lx",op,(unsigned long)hr);
        throw Failure{};
    }
}
#define DX(call) do { step(#call); check((call),#call); } while (0)
template<class T> struct Ref {
    T *p=nullptr;
    Ref()=default;
    Ref(const Ref&)=delete;
    Ref& operator=(const Ref&)=delete;
    ~Ref(){if(p)p->Release();}
    T *operator->() const {return p;}
};
struct Screen {float x,y,z,rhw; DWORD color; float u,v;};
struct Clip {float x,y,z; DWORD color;};
constexpr DWORD screen_fvf=D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1;
constexpr DWORD clip_fvf=D3DFVF_XYZ|D3DFVF_DIFFUSE;

struct Fixture {
    UINT w=32,h=32;
    HWND window=nullptr;
    Ref<IDirect3D9Ex> api;
    Ref<IDirect3DDevice9Ex> dev;
    D3DPRESENT_PARAMETERS pp{};
    void init(Case c) {
        window=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"D3D9 suite 650",WS_POPUP|WS_VISIBLE,
                               16,16,w,h,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if (!window) {step("CreateWindowExW failed");throw Failure{};}
        UpdateWindow(window);
        DX(Direct3DCreate9Ex(D3D_SDK_VERSION,&api.p));
        UINT ordinal;
        DX(probe_d3d9_select(api.p,PROBE_OURS,&ordinal));
        pp.Windowed=TRUE; pp.hDeviceWindow=window; pp.SwapEffect=D3DSWAPEFFECT_DISCARD;
        pp.BackBufferWidth=w; pp.BackBufferHeight=h; pp.BackBufferCount=1;
        pp.BackBufferFormat=D3DFMT_X8R8G8B8; pp.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
        pp.EnableAutoDepthStencil=c==Bias || c==Slope || c==ClearStencil || c==ClearDepth || c==ZWrite || c==ZReadOnly;
        pp.AutoDepthStencilFormat=c==ClearStencil ? D3DFMT_D24S8 : D3DFMT_D16;
        D3DDISPLAYMODEEX mode={}; mode.Size=sizeof(mode);
        if(c==Gamma){
            DX(api->GetAdapterDisplayModeEx(ordinal,&mode,nullptr));
            pp.Windowed=FALSE; pp.BackBufferWidth=mode.Width; pp.BackBufferHeight=mode.Height;
            pp.BackBufferFormat=mode.Format; pp.FullScreen_RefreshRateInHz=mode.RefreshRate;
        }
        if(c==Interval) pp.PresentationInterval=D3DPRESENT_INTERVAL_ONE;
        DX(api->CreateDeviceEx(ordinal,D3DDEVTYPE_HAL,window,D3DCREATE_HARDWARE_VERTEXPROCESSING,
                               &pp,c==Gamma ? &mode : nullptr,&dev.p));
        if(!probe_d3d9_verify(dev.p,PROBE_OURS,ordinal)){step("unexpected HAL or UMD");throw Failure{};}
    }
    void rs(D3DRENDERSTATETYPE state,DWORD v){DX(dev->SetRenderState(state,v));}
    void ts(UINT stage,D3DTEXTURESTAGESTATETYPE state,DWORD v){DX(dev->SetTextureStageState(stage,state,v));}
    void clear(DWORD color,DWORD flags=D3DCLEAR_TARGET,float depth=1,DWORD stencil=0){
        DX(dev->Clear(0,nullptr,flags,color,depth,stencil));
    }
    void setup() {
        rs(D3DRS_ZENABLE,FALSE); rs(D3DRS_LIGHTING,FALSE); rs(D3DRS_CULLMODE,D3DCULL_NONE);
        ts(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1); ts(0,D3DTSS_COLORARG1,D3DTA_DIFFUSE);
        ts(0,D3DTSS_ALPHAOP,D3DTOP_SELECTARG1); ts(0,D3DTSS_ALPHAARG1,D3DTA_DIFFUSE);
        DX(dev->SetFVF(screen_fvf));
    }
    void quad(DWORD c,float z=.5f,UINT right=32){
        const float r=right-.5f,b=h-.5f;
        const Screen v[]={{-.5f,-.5f,z,1,c,0,0},{r,-.5f,z,1,c,1,0},
                          {-.5f,b,z,1,c,0,1},{r,b,z,1,c,1,1}};
        DX(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(*v)));
    }
    void texture(UINT stage,Ref<IDirect3DTexture9>& tex,UINT width,UINT height,const DWORD *data,
                 D3DTEXTUREFILTERTYPE filter) {
        DX(dev->CreateTexture(width,height,1,D3DUSAGE_DYNAMIC,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&tex.p,nullptr));
        D3DLOCKED_RECT locked;
        DX(tex->LockRect(0,&locked,nullptr,D3DLOCK_DISCARD));
        for(UINT y=0;y<height;++y)
            memcpy(static_cast<BYTE*>(locked.pBits)+y*locked.Pitch,data+y*width,width*4);
        DX(tex->UnlockRect(0));
        DX(dev->SetTexture(stage,tex.p));
        DX(dev->SetSamplerState(stage,D3DSAMP_MINFILTER,filter));
        DX(dev->SetSamplerState(stage,D3DSAMP_MAGFILTER,filter));
        DX(dev->SetSamplerState(stage,D3DSAMP_ADDRESSU,D3DTADDRESS_CLAMP));
        DX(dev->SetSamplerState(stage,D3DSAMP_ADDRESSV,D3DTADDRESS_CLAMP));
        ts(stage,D3DTSS_TEXCOORDINDEX,0);
        ts(stage,D3DTSS_COLORARG1,D3DTA_TEXTURE); ts(stage,D3DTSS_COLORARG2,D3DTA_CURRENT);
        ts(stage,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
        ts(stage,D3DTSS_ALPHAARG1,D3DTA_TEXTURE); ts(stage,D3DTSS_ALPHAOP,D3DTOP_SELECTARG1);
    }
    void indexed(){
        const Screen v[]={{0,0,.5f,1,red,0,0},{-.5f,-.5f,.5f,1,green,0,0},
            {31.5f,-.5f,.5f,1,green,0,0},{-.5f,31.5f,.5f,1,green,0,0},{31.5f,31.5f,.5f,1,green,0,0}};
        const WORD idx[]={0,1,2,2,1,3};
        Ref<IDirect3DVertexBuffer9> vb; Ref<IDirect3DIndexBuffer9> ib;
        DX(dev->CreateVertexBuffer(sizeof v,D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY,screen_fvf,D3DPOOL_DEFAULT,&vb.p,nullptr));
        DX(dev->CreateIndexBuffer(sizeof idx,D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY,D3DFMT_INDEX16,D3DPOOL_DEFAULT,&ib.p,nullptr));
        void *p;
        DX(vb->Lock(0,sizeof v,&p,D3DLOCK_DISCARD)); memcpy(p,v,sizeof v); DX(vb->Unlock());
        DX(ib->Lock(0,sizeof idx,&p,D3DLOCK_DISCARD)); memcpy(p,idx,sizeof idx); DX(ib->Unlock());
        DX(dev->SetStreamSource(0,vb.p,0,sizeof(Screen))); DX(dev->SetIndices(ib.p));
        DX(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST,1,0,4,0,2));
    }
    void streams(bool instanced){
        const float pos[]={0,0,-1,1,.5f,1,1,.5f,-1,-1,.5f,1,-1,.5f};
        const DWORD colors[]={red,instanced?0xff200000:blue,instanced?0xff003000:blue,blue,blue};
        const WORD idx[]={0,1,2,2,1,3};
        D3DVERTEXELEMENT9 decl[]={{0,0,D3DDECLTYPE_FLOAT3,0,D3DDECLUSAGE_POSITION,0},
            {1,0,D3DDECLTYPE_D3DCOLOR,0,D3DDECLUSAGE_COLOR,0},D3DDECL_END()};
        Ref<IDirect3DVertexDeclaration9> vd; Ref<IDirect3DIndexBuffer9> ib;
        Ref<IDirect3DVertexBuffer9> vb[2]; void *p;
        DX(dev->CreateVertexDeclaration(decl,&vd.p)); DX(dev->SetVertexDeclaration(vd.p));
        for(UINT i=0;i<2;++i){
            UINT n=i?sizeof colors:sizeof pos;
            DX(dev->CreateVertexBuffer(n,D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY,0,D3DPOOL_DEFAULT,&vb[i].p,nullptr));
            DX(vb[i]->Lock(0,n,&p,D3DLOCK_DISCARD));
            memcpy(p,i?static_cast<const void*>(colors):static_cast<const void*>(pos),n);
            DX(vb[i]->Unlock()); DX(dev->SetStreamSource(i,vb[i].p,i?4:8,i?4:12));
        }
        DX(dev->CreateIndexBuffer(sizeof idx,D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY,D3DFMT_INDEX16,D3DPOOL_DEFAULT,&ib.p,nullptr));
        DX(ib->Lock(0,sizeof idx,&p,D3DLOCK_DISCARD)); memcpy(p,idx,sizeof idx); DX(ib->Unlock());
        DX(dev->SetIndices(ib.p));
        if(instanced){
            rs(D3DRS_ALPHABLENDENABLE,TRUE);rs(D3DRS_SRCBLEND,D3DBLEND_ONE);rs(D3DRS_DESTBLEND,D3DBLEND_ONE);
            DX(dev->SetStreamSourceFreq(0,D3DSTREAMSOURCE_INDEXEDDATA|4));
            DX(dev->SetStreamSourceFreq(1,D3DSTREAMSOURCE_INSTANCEDATA|2));
        }
        DX(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST,0,0,4,0,2));
        DX(dev->SetStreamSourceFreq(0,1));DX(dev->SetStreamSourceFreq(1,1));
    }
    void clipQuad(DWORD color){
        const Clip v[]={{-1,1,.5f,color},{1,1,.5f,color},{-1,-1,.5f,color},{1,-1,.5f,color}};
        DX(dev->SetFVF(clip_fvf)); DX(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(*v)));
    }
    void stretch(){
        Ref<IDirect3DSurface9> src,back;
        DX(dev->CreateRenderTarget(2,2,D3DFMT_X8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&src.p,nullptr));
        for(LONG y=0;y<2;++y)for(LONG x=0;x<2;++x){
            RECT r={x,y,x+1,y+1}; DX(dev->ColorFill(src.p,&r,texels[2*y+x]));
        }
        DX(dev->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&back.p));
        DX(dev->StretchRect(src.p,nullptr,back.p,nullptr,D3DTEXF_POINT));
    }
    template<class Expected> void pixels(Expected expected,unsigned tolerance=0) {
        Ref<IDirect3DSurface9> src,cpu;
        DX(dev->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&src.p));
        D3DSURFACE_DESC desc;
        DX(src->GetDesc(&desc));
        if(desc.Width!=w || desc.Height!=h || desc.Format!=D3DFMT_X8R8G8B8){
            step("unexpected backbuffer dimensions or format");throw Failure{};
        }
        DX(dev->CreateOffscreenPlainSurface(w,h,desc.Format,D3DPOOL_SYSTEMMEM,&cpu.p,nullptr));
        DX(dev->GetRenderTargetData(src.p,cpu.p));
        D3DLOCKED_RECT lock;
        DX(cpu->LockRect(&lock,nullptr,D3DLOCK_READONLY));
        for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
            const auto row=reinterpret_cast<const DWORD*>(static_cast<const BYTE*>(lock.pBits)+y*lock.Pitch);
            DWORD got=row[x]&0xffffff, want=expected(x,y)&0xffffff;
            for(unsigned shift=0;shift<24;shift+=8) {
                if(unsigned(std::abs(int((got>>shift)&255)-int((want>>shift)&255)))<=tolerance)continue;
                cpu->UnlockRect();
                std::snprintf(report->text,sizeof(report->text),"first-diff=(%u,%u) expected=%06lx actual=%06lx tolerance=%u",
                    x,y,(unsigned long)want,(unsigned long)got,tolerance);
                throw Failure{};
            }
        }
        DX(cpu->UnlockRect());
    }
};

static DWORD expected(Case c,UINT x,UINT y){
    switch(c){
    case ClearColor: return 0xff173b91;
    case ClearRect: return x>=3 && x<17 && y>=5 && y<23 ? red : black;
    case ClearDepth: case ClearStencil: return x<16 ? green : black;
    case Triangle: return x>=4 && y>=4 && x+y<24 ? green : black;
    case Point: case Stretch: return texels[(y>=16)*2+(x>=16)];
    case Linear: {
        // At pixel x, u=(x+.5)/32. Interpolate between texel centres at .25 and .75.
        auto ramp=[](UINT pos){return std::clamp(int(12*pos)-90,0,192);};
        return D3DCOLOR_XRGB(ramp(x),ramp(y),0);
    }
    case Modulate: return 0xff200000; // (64,0,32) * (128,64,0) / 255
    case Add: return 0xffc04020;
    case BlendOver: return 0xff80007f;
    case BlendAdd: return 0xff603030;
    case BlendDest: return 0xff004000;
    case AlphaPass: case BaseVertex: case ZWrite: return green;
    case AlphaReject: return black;
    case ZReadOnly: return red;
    case VolumeLinear: return 0xff808080;
    case Math: return x>=8 && x<24 ? 0xff4080bf : black;
    case Cascade: return 0xff0000ff;
    case Fog: return 0xff80407f;
    case Bias: return x<16 ? black : green;
    case Slope: return x<12 ? green : black;
    case Volume: return x<16 ? 0xff404040 : 0xffc0c0c0;
    case Instances: return x>=8 && x<24 ? 0xff006040 : black;
    case Streams: case Shader: return x>=8 && x<24 ? red : black;
    case Scissor: return x>=7 && x<20 && y>=9 && y<26 ? green : black;
    case Viewport: return x>=6 && x<22 && y>=8 && y<20 ? green : black;
    case Readback: return x<11 ? 0xff102030 : 0xff9a7856;
    case Reset: return 0xff735126;
    default: return black;
    }
}

static void runCase(Case c){
    Fixture f;
    f.init(c);
    auto &d=f.dev;
    if(c==Caps91){
        D3DCAPS9 k;DX(d->GetDeviceCaps(&k));
#define REQUIRE(expr) do {if(!(expr)){step(#expr);throw Failure{};}}while(0)
#define BITS(field, mask) REQUIRE((k.field&(mask))==(mask))
        BITS(Caps2,D3DCAPS2_DYNAMICTEXTURES|D3DCAPS2_FULLSCREENGAMMA);
        BITS(PresentationIntervals,D3DPRESENT_INTERVAL_IMMEDIATE|D3DPRESENT_INTERVAL_ONE);
        BITS(PrimitiveMiscCaps,D3DPMISCCAPS_COLORWRITEENABLE);
        BITS(ShadeCaps,D3DPSHADECAPS_ALPHAGOURAUDBLEND|D3DPSHADECAPS_COLORGOURAUDRGB|
            D3DPSHADECAPS_FOGGOURAUD|D3DPSHADECAPS_SPECULARGOURAUDRGB);
        const DWORD filters=D3DPTFILTERCAPS_MINFLINEAR|D3DPTFILTERCAPS_MINFPOINT|D3DPTFILTERCAPS_MAGFLINEAR|D3DPTFILTERCAPS_MAGFPOINT;
        BITS(TextureFilterCaps,filters);BITS(StretchRectFilterCaps,filters);
        BITS(TextureCaps,D3DPTEXTURECAPS_ALPHA|D3DPTEXTURECAPS_PERSPECTIVE|D3DPTEXTURECAPS_CUBEMAP|D3DPTEXTURECAPS_MIPMAP);
        REQUIRE(!!(k.TextureCaps&D3DPTEXTURECAPS_POW2)==!!(k.TextureCaps&D3DPTEXTURECAPS_NONPOW2CONDITIONAL));
        BITS(TextureAddressCaps,D3DPTADDRESSCAPS_WRAP|D3DPTADDRESSCAPS_CLAMP|D3DPTADDRESSCAPS_MIRROR|D3DPTADDRESSCAPS_INDEPENDENTUV);
        BITS(TextureOpCaps,D3DTEXOPCAPS_DISABLE|D3DTEXOPCAPS_MODULATE|D3DTEXOPCAPS_SELECTARG1|D3DTEXOPCAPS_SELECTARG2);
        DWORD blend=D3DPBLENDCAPS_INVSRCALPHA|D3DPBLENDCAPS_ONE|D3DPBLENDCAPS_SRCALPHA|D3DPBLENDCAPS_ZERO;
        BITS(SrcBlendCaps,blend|D3DPBLENDCAPS_INVDESTALPHA|D3DPBLENDCAPS_INVDESTCOLOR);
        BITS(DestBlendCaps,blend|D3DPBLENDCAPS_INVSRCCOLOR);
        BITS(ZCmpCaps,D3DPCMPCAPS_ALWAYS|D3DPCMPCAPS_LESSEQUAL);
        BITS(RasterCaps,D3DPRASTERCAPS_DEPTHBIAS|D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS);
        BITS(StencilCaps,D3DSTENCILCAPS_TWOSIDED);
        REQUIRE(k.MaxTextureWidth>=2048 && k.MaxTextureHeight>=2048);
        REQUIRE(k.NumSimultaneousRTs>=1 && k.MaxSimultaneousTextures>=8 && k.MaxTextureBlendStages>=8);
        REQUIRE(k.PixelShaderVersion>=D3DPS_VERSION(2,0));
        REQUIRE(k.MaxPrimitiveCount>=65535 && k.MaxVertexIndex>=65534 && k.MaxVolumeExtent>=256);
        REQUIRE(!k.MaxTextureRepeat || k.MaxTextureRepeat>=128);
        REQUIRE(k.MaxAnisotropy>=2 && k.MaxVertexW==0.f && k.MaxStreams>=2);
#undef BITS
#undef REQUIRE
        return;
    }
    if(c==Gamma){
        D3DCAPS9 caps; DX(d->GetDeviceCaps(&caps));
        if(!(caps.Caps2&D3DCAPS2_FULLSCREENGAMMA)){step("missing FULLSCREENGAMMA");throw Failure{};}
        D3DGAMMARAMP original,want,got;
        d->GetGammaRamp(0,&original);
        for(unsigned i=0;i<256;++i){want.red[i]=WORD(i*i*257/255);want.green[i]=WORD(257*i);want.blue[i]=WORD(257*i);}
        d->SetGammaRamp(0,D3DSGR_NO_CALIBRATION,&want);d->GetGammaRamp(0,&got);
        d->SetGammaRamp(0,D3DSGR_NO_CALIBRATION,&original);
        if(memcmp(&want,&got,sizeof got)){step("gamma LUT roundtrip mismatch");throw Failure{};} return;
    }
    if(c==Event){
        Ref<IDirect3DQuery9> query; DX(d->CreateQuery(D3DQUERYTYPE_EVENT,&query.p));
        f.clear(red);DX(query->Issue(D3DISSUE_END)); BOOL done=FALSE; HRESULT hr;
        do {hr=query->GetData(&done,sizeof(done),D3DGETDATA_FLUSH);if(hr==S_FALSE) Sleep(1);} while(hr==S_FALSE);
        DX(hr); if(done!=TRUE){step("completed event returned FALSE");throw Failure{};}
        f.pixels([](UINT,UINT){return red;});return;
    }
    if(c==DeviceState){
        DX(d->TestCooperativeLevel());
        HRESULT hr=d->CheckDeviceState(nullptr);
        if(hr!=D3D_OK) {
            std::snprintf(report->text,sizeof(report->text),"CheckDeviceState hr=0x%08lx",(unsigned long)hr);
            throw Failure{};
        }
        f.clear(green); f.pixels([](UINT,UINT){return green;}); return;
    }
    if(c==Present || c==Interval){
        for(DWORD color : {red,green,blue}){
            f.clear(color); f.pixels([=](UINT,UINT){return color;});
            step("PresentEx"); HRESULT hr=d->PresentEx(nullptr,nullptr,nullptr,nullptr,0);
            if(hr!=D3D_OK){
                std::snprintf(report->text,sizeof(report->text),"PresentEx hr=0x%08lx",(unsigned long)hr);
                throw Failure{};
            }
        }
        return;
    }
    if(c==Reset){
        f.clear(blue); f.pixels([](UINT,UINT){return blue;});
        DX(d->Reset(&f.pp));
        f.clear(red); f.pixels([](UINT,UINT){return red;});
        f.w=48; f.h=24;
        if(!SetWindowPos(f.window,nullptr,0,0,f.w,f.h,SWP_NOZORDER|SWP_NOMOVE)){
            step("SetWindowPos failed"); throw Failure{};
        }
        f.pp.BackBufferWidth=f.w; f.pp.BackBufferHeight=f.h;
        DX(d->ResetEx(&f.pp,nullptr)); f.clear(0xff735126);
    } else if(c==Stretch){
        f.clear(blue); f.stretch();
    } else if(c==ClearColor) {
        f.clear(0xff173b91);
    } else if(c==Readback || c==ClearRect){
        f.clear(c==Readback ? 0xff9a7856 : black);
        D3DRECT rect=c==Readback ? D3DRECT{0,0,11,32} : D3DRECT{3,5,17,23};
        DX(d->Clear(1,&rect,D3DCLEAR_TARGET,c==Readback ? 0xff102030 : red,1,0));
    } else {
        f.setup(); f.clear(c==BlendOver ? blue : c==BlendAdd ? 0xff402010 :
                           c==BlendDest ? 0xff0080ff : black);
        Ref<IDirect3DTexture9> tex0,tex1,stages[8];
        Ref<IDirect3DVolumeTexture9> volume;
        if(c==Math){
            DWORD white=0xffffffff;
            f.texture(0,tex0,1,1,&white,D3DTEXF_POINT);
            DX(d->SetTexture(15,tex0.p));DX(d->SetTexture(0,nullptr));
        }
        if(c==Cascade){
            for(UINT i=0;i<8;++i){
                DWORD v=black|(1u<<i);f.texture(i,stages[i],1,1,&v,D3DTEXF_POINT);
                if(i)f.ts(i,D3DTSS_COLOROP,D3DTOP_ADD);
            }
        }
        if(c==Volume || c==VolumeLinear){
            DX(d->CreateVolumeTexture(256,256,256,1,D3DUSAGE_DYNAMIC,D3DFMT_L8,D3DPOOL_DEFAULT,&volume.p,nullptr));
            D3DLOCKED_BOX lock;DX(volume->LockBox(0,&lock,nullptr,D3DLOCK_DISCARD));
            BYTE *last=static_cast<BYTE*>(lock.pBits)+255*lock.SlicePitch;
            for(INT y=0;y<256;++y){memset(last+y*lock.RowPitch,64,128);memset(last+y*lock.RowPitch+128,192,128);}
            if(c==VolumeLinear){
                BYTE *prev=last-lock.SlicePitch;
                for(INT y=0;y<256;++y){memset(prev+y*lock.RowPitch,64,256);memset(last+y*lock.RowPitch,192,256);}
            }
            DX(volume->UnlockBox(0));DX(d->SetTexture(0,volume.p));f.ts(0,D3DTSS_COLORARG1,D3DTA_TEXTURE);
            DX(d->SetSamplerState(0,D3DSAMP_ADDRESSW,D3DTADDRESS_CLAMP));
            DWORD filter=c==VolumeLinear?D3DTEXF_LINEAR:D3DTEXF_POINT;
            DX(d->SetSamplerState(0,D3DSAMP_MINFILTER,filter));DX(d->SetSamplerState(0,D3DSAMP_MAGFILTER,filter));
        }
        Ref<IDirect3DVertexShader9> vs; Ref<IDirect3DPixelShader9> ps;
        if(c==Point || c==Linear)
            f.texture(0,tex0,2,2,texels,c==Point ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        if(c==Modulate || c==Add){
            const DWORD a=0xff400020,b=0xff804000;
            f.texture(0,tex0,1,1,&a,D3DTEXF_POINT); f.texture(1,tex1,1,1,&b,D3DTEXF_POINT);
            f.ts(1,D3DTSS_COLOROP,c==Add ? D3DTOP_ADD : D3DTOP_MODULATE);
        }
        if(c==ClearStencil) {
            f.clear(0,D3DCLEAR_STENCIL,1,0x34); f.clear(0,D3DCLEAR_STENCIL,1,0x35);
            f.rs(D3DRS_STENCILENABLE,TRUE); f.rs(D3DRS_STENCILFUNC,D3DCMP_EQUAL);
            f.rs(D3DRS_STENCILMASK,255); f.rs(D3DRS_STENCILPASS,D3DSTENCILOP_KEEP);
        }
        if(c==ClearDepth || c==ZReadOnly || c==ZWrite){
            f.clear(0,D3DCLEAR_ZBUFFER,0); f.clear(0,D3DCLEAR_ZBUFFER,c==ClearDepth ? .5f : 1.f);
            f.rs(D3DRS_ZENABLE,TRUE); f.rs(D3DRS_ZFUNC,D3DCMP_LESS);
            f.rs(D3DRS_ZWRITEENABLE,c==ZWrite);
        }
        DX(d->BeginScene());
        switch(c){
        case Cascade: f.quad(black);break;
        case Streams: case Instances:
            DX(d->CreateVertexShader(vs_2_0,&vs.p));DX(d->CreatePixelShader(ps_2_0,&ps.p));
            DX(d->SetVertexShader(vs.p));DX(d->SetPixelShader(ps.p));f.streams(c==Instances);break;
        case Volume: case VolumeLinear: {
            struct V {float x,y,z,rhw;DWORD c;float u,v,w;};
            V v[]={{-.5f,-.5f,.5f,1,red,0,0,1},{31.5f,-.5f,.5f,1,red,1,0,1},
                   {-.5f,31.5f,.5f,1,red,0,1,1},{31.5f,31.5f,.5f,1,red,1,1,1}};
            if(c==VolumeLinear)for(auto &vertex:v)vertex.w=255.f/256.f;
            DX(d->SetFVF(screen_fvf|D3DFVF_TEXCOORDSIZE3(0)));
            DX(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(*v)));break;
        }
        case Fog: {
            struct V {float x,y,z,rhw;DWORD c,s;};
            V v[]={{-.5f,-.5f,.5f,1,red,0x80008000},{31.5f,-.5f,.5f,1,red,0x80008000},
                {-.5f,31.5f,.5f,1,red,0x80008000},{31.5f,31.5f,.5f,1,red,0x80008000}};
            f.rs(D3DRS_FOGENABLE,TRUE);f.rs(D3DRS_FOGCOLOR,blue);f.rs(D3DRS_SPECULARENABLE,TRUE);
            DX(d->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_SPECULAR));
            DX(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(*v)));break;
        }
        case Bias: case Slope: {
            f.clear(0,D3DCLEAR_ZBUFFER,.5f);f.rs(D3DRS_ZENABLE,TRUE);f.rs(D3DRS_ZFUNC,D3DCMP_LESS);
            float dz=c==Bias?.125f:4.f;DWORD bits;memcpy(&bits,&dz,4);
            f.rs(c==Bias?D3DRS_DEPTHBIAS:D3DRS_SLOPESCALEDEPTHBIAS,bits);
            if(c==Bias){
                f.quad(red,.4375f,16); f.rs(D3DRS_DEPTHBIAS,0);
                RECT r={16,0,32,32};DX(d->SetScissorRect(&r));f.rs(D3DRS_SCISSORTESTENABLE,TRUE);f.quad(green,.4375f);
            } else {
                const Screen v[]={{-.5f,-.5f,.25f,1,green,0,0},{31.5f,-.5f,.75f,1,green,0,0},
                    {-.5f,31.5f,.25f,1,green,0,0},{31.5f,31.5f,.75f,1,green,0,0}};
                DX(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(*v)));
            } break;
        }
        case Triangle: {
            const Screen v[]={{4,4,.5f,1,green,0,0},{20,4,.5f,1,green,0,0},{4,20,.5f,1,green,0,0}};
            DX(d->DrawPrimitiveUP(D3DPT_TRIANGLELIST,1,v,sizeof(*v))); break;
        }
        case ClearStencil:
            f.rs(D3DRS_STENCILREF,0x34); f.quad(red);
            f.rs(D3DRS_STENCILREF,0x35); f.quad(green,.5f,16); break;
        case ClearDepth: f.quad(red,.75f); f.quad(green,.25f,16); break;
        case ZWrite: case ZReadOnly: f.quad(green,.25f); f.quad(red,.75f); break;
        case Point: case Linear: case Modulate: case Add: f.quad(0xffffffff); break;
        case AlphaPass: case AlphaReject:
            f.rs(D3DRS_ALPHATESTENABLE,TRUE); f.rs(D3DRS_ALPHAFUNC,D3DCMP_GREATER);
            f.rs(D3DRS_ALPHAREF,c==AlphaPass ? 127 : 128); f.quad(0x8000ff00); break;
        case BlendOver: case BlendAdd: case BlendDest:
            f.rs(D3DRS_ALPHABLENDENABLE,TRUE);
            f.rs(D3DRS_SRCBLEND,c==BlendOver ? D3DBLEND_SRCALPHA :
                                c==BlendAdd ? D3DBLEND_ONE : D3DBLEND_DESTCOLOR);
            f.rs(D3DRS_DESTBLEND,c==BlendOver ? D3DBLEND_INVSRCALPHA :
                                 c==BlendAdd ? D3DBLEND_ONE : D3DBLEND_ZERO);
            f.quad(c==BlendOver ? 0x80ff0000 : c==BlendAdd ? 0xff201020 : 0xffff8000); break;
        case Scissor: {
            RECT rect={7,9,20,26}; DX(d->SetScissorRect(&rect)); f.rs(D3DRS_SCISSORTESTENABLE,TRUE);
            f.quad(green); break;
        }
        case Viewport: {
            D3DVIEWPORT9 vp={6,8,16,12,0,1}; DX(d->SetViewport(&vp));
            D3DMATRIX identity{}; for(int i=0;i<4;++i)identity.m[i][i]=1;
            DX(d->SetTransform(D3DTS_WORLD,&identity)); DX(d->SetTransform(D3DTS_VIEW,&identity));
            DX(d->SetTransform(D3DTS_PROJECTION,&identity)); f.clipQuad(green); break;
        }
        case BaseVertex: f.indexed(); break;
        case Shader: case Math:
            DX(d->CreateVertexShader(vs_2_0,&vs.p)); DX(d->CreatePixelShader(c==Math?ps_2_math:ps_2_0,&ps.p));
            DX(d->SetVertexShader(vs.p)); DX(d->SetPixelShader(ps.p)); f.clipQuad(blue); break;
        default: step("unhandled draw case"); throw Failure{};
        }
        DX(d->EndScene());
    }
    unsigned tolerance=(c==Math || c==VolumeLinear || c==Fog || c==Linear || c==Modulate || c==BlendOver || c==BlendDest) ? 1 : 0;
    f.pixels([=](UINT x,UINT y){return expected(c,x,y);},tolerance);
}

static bool launch(const wchar_t *exe,Case c) {
    wchar_t name[96],command[32768];
    swprintf(name,96,L"Local\\d3d9suite650b-%lu-%u",GetCurrentProcessId(),unsigned(c));
    HANDLE map=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Report),name);
    auto data=map ? static_cast<Report*>(MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(Report))) : nullptr;
    bool pass=false;
    const char *reason="shared report allocation failed";
    if(data){
        strcpy(data->text,"starting child");
        int len=swprintf(command,32768,L"\"%ls\" --child %u %ls",exe,unsigned(c),name);
        STARTUPINFOW start{};start.cb=sizeof(start);
        PROCESS_INFORMATION proc{};
        if(len<=0 || !CreateProcessW(exe,command,nullptr,nullptr,FALSE,0,nullptr,nullptr,&start,&proc)){
            std::snprintf(data->text,sizeof(data->text),"CreateProcessW error=%lu",GetLastError());
        } else {
            CloseHandle(proc.hThread);
            DWORD wait=WaitForSingleObject(proc.hProcess,30000),exit=~0u;
            if(wait==WAIT_OBJECT_0 && GetExitCodeProcess(proc.hProcess,&exit)){
                pass=exit==0 && !strcmp(data->text,"ok");
                if(!pass && exit!=1){
                    char last[256]; std::snprintf(last,sizeof(last),"%.240s",data->text);
                    std::snprintf(data->text,sizeof(data->text),"exit=0x%08lx last=%s",exit,last);
                }
            } else {
                TerminateProcess(proc.hProcess,99); WaitForSingleObject(proc.hProcess,1000);
                char last[256]; std::snprintf(last,sizeof(last),"%.240s",data->text);
                std::snprintf(data->text,sizeof(data->text),"%s last=%s",wait==WAIT_TIMEOUT?"timeout=30s":"wait-failed",last);
            }
            CloseHandle(proc.hProcess);
        }
        reason=data->text;
    }
    std::printf("RESULT %s %s %s\n",names[c],pass?"PASS":"FAIL",pass?"first-diff=none":reason);std::fflush(stdout);
    if(data)UnmapViewOfFile(data);
    if(map)CloseHandle(map);
    return pass;
}

int wmain(int argc,wchar_t **argv){
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    if(argc==4 && !wcscmp(argv[1],L"--child")){
        wchar_t *end=nullptr; long id=wcstol(argv[2],&end,10);
        if(!*argv[2] || *end || id<0 || id>=Count)return 2;
        HANDLE map=OpenFileMappingW(FILE_MAP_WRITE,FALSE,argv[3]);if(!map)return 2;
        report=static_cast<Report*>(MapViewOfFile(map,FILE_MAP_WRITE,0,0,sizeof(Report)));
        if(!report){CloseHandle(map);return 2;}
        int code=0;
        try {runCase(static_cast<Case>(id));step("ok");}
        catch(const Failure&){code=1;}
        UnmapViewOfFile(report);CloseHandle(map);return code;
    }
    if(argc!=1)return 2;
    wchar_t exe[32768];DWORD n=GetModuleFileNameW(nullptr,exe,32768);
    if(!n || n>=32768)return 2;
    int passed=0;
    for(int i=0;i<Count;++i)passed+=launch(exe,static_cast<Case>(i));
    std::printf("RESULT d3d9suite650b pass=%d fail=%d\n",passed,Count-passed);
    return passed==Count ? 0 : 1;
}
