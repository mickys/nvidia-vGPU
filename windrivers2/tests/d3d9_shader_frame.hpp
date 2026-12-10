// SPDX-License-Identifier: MIT
// Each executable exercises one frame variation and checks the render target.
#pragma once
#include "d3d9_probe.hpp"
#include <cstdio>

enum class FrameCase { declaration, vertex, pixel, constants, sampler, locks,
                       target, depth, blend, stretch, upload, arithmetic, flow, cube,
                       raster, mrt, mipmap, query, userdraw, anisotropy, fill, subroutine, multisampler, cubemips, mrtdepth, mrtquery, fixedlight };

template<class T> struct FrameObject {
    T *p = nullptr;
    ~FrameObject() { if (p) p->Release(); }
    T *operator->() const { return p; }
};

#define FRAME_CALL(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) { \
    fprintf(stderr, "%s returned 0x%08lx\n", #call, (unsigned long)hr_); return 1; } } while (0)

inline int shader_frame(FrameCase which, const char *name)
{
    HWND window = CreateWindowA("STATIC", "shader frame", WS_OVERLAPPEDWINDOW,
        0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
    FrameObject<IDirect3D9> runtime{Direct3DCreate9(D3D_SDK_VERSION)};
    FrameObject<IDirect3DDevice9> dev;
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = pp.BackBufferHeight = 32;
    pp.hDeviceWindow = window;
    FRAME_CALL(d3d9_create(runtime.p, PROBE_OURS, pp, &dev.p));

    FrameObject<IDirect3DSurface9> rt, z, read, scaled;
    FRAME_CALL(dev->CreateRenderTarget(32,32,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&rt.p,nullptr));
    FRAME_CALL(dev->SetRenderTarget(0,rt.p));
    FRAME_CALL(dev->CreateDepthStencilSurface(32,32,D3DFMT_D24S8,D3DMULTISAMPLE_NONE,0,TRUE,&z.p,nullptr));
    FRAME_CALL(dev->SetDepthStencilSurface(z.p));
    if (which == FrameCase::target) {
        FRAME_CALL(dev->SetDepthStencilSurface(nullptr));
        FRAME_CALL(dev->SetDepthStencilSurface(z.p));
    }

    const D3DVERTEXELEMENT9 elements[] = {
        {0,0,D3DDECLTYPE_FLOAT4,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_POSITION,0},
        {0,16,D3DDECLTYPE_FLOAT2,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_TEXCOORD,0},
        D3DDECL_END()
    };
    FrameObject<IDirect3DVertexDeclaration9> decl;
    FRAME_CALL(dev->CreateVertexDeclaration(elements,&decl.p));
    FRAME_CALL(dev->SetVertexDeclaration(decl.p));
    if (which == FrameCase::declaration) {
        FrameObject<IDirect3DVertexDeclaration9> bound;
        FRAME_CALL(dev->GetVertexDeclaration(&bound.p));
        if (bound.p != decl.p) return 1;
    }

    // vs_2_0: dcl_position v0; dcl_texcoord v1; mul oPos,v0,c1; mov oT0.xy,v1
    const DWORD vcode[] = {0xfffe0200,0x0200001f,0x80000000,0x900f0000,
        0x0200001f,0x80000005,0x900f0001,0x03000005,0xc00f0000,0x90e40000,0xa0e40001,
        0x02000001,0xe0030000,0x90e40001,0xffff};
    // ps_2_0: dcl t0.xy; dcl_2d s0; texld r0,t0,s0; mul oC0,r0,c2
    const DWORD pcode[] = {0xffff0200,0x0200001f,0x80000000,0xb0030000,
        0x0200001f,0x90000000,0xa00f0800,0x03000042,0x800f0000,0xb0e40000,0xa0e40800,
        0x03000005,0x800f0800,0x80e40000,0xa0e40002,0xffff};
    FrameObject<IDirect3DVertexShader9> vs;
    FrameObject<IDirect3DPixelShader9> ps;
    const DWORD vcode3[] = {0xfffe0300,0x0200001f,0x80000000,0x900f0000,
        0x0200001f,0x80000005,0x900f0001,0x0200001f,0x80000000,0xe00f0000,
        0x0200001f,0x80000005,0xe0030001,0x03000005,0xe00f0000,0x90e40000,0xa0e40001,
        0x02000001,0xe0030001,0x90e40001,0xffff};
    FRAME_CALL(dev->CreateVertexShader((which == FrameCase::flow || which == FrameCase::subroutine) ? vcode3 : vcode,&vs.p));
    // ps_2_0: operate on the sample with a local DEF, a source swizzle
    // and a partial write before moving the result to the output.
    const DWORD arithmetic[] = {0xffff0200,0x0200001f,0x80000000,0xb0030000,
        0x0200001f,0x90000000,0xa00f0800,0x05000051,0xa00f0000,0,0x3f800000,0,0x3f800000,
        0x03000042,0x800f0000,0xb0e40000,0xa0e40800,
        0x03000005,0x800f0001,0x80e40000,0xa0e40000,
        0x03000002,0x80010001,0x80550000,0xa0000000,
        0x02000001,0x800f0800,0x80e40001,0xffff};
    // ps_3_0: select c2 under b0 and repeat the addition i0.x times.
    const DWORD flow[] = {0xffff0300,0x05000051,0xa00f0000,0,0,0,0,
        0x02000001,0x800f0000,0xa0e40000,0x01000028,0xe0e40800,
        0x01000026,0xf0e40000,0x03000002,0x800f0000,0x80e40000,0xa0e40002,
        0x00000027,0x0000002a,0x02000001,0x800f0000,0xa0e40000,0x0000002b,
        0x02000001,0x800f0800,0x80e40000,0xffff};
    // ps_2_0: write a different constant to each render target.
    const DWORD mrt[] = {0xffff0200,0x02000001,0x800f0800,0xa0e40001,
        0x02000001,0x800f0801,0xa0e40002,0xffff};
    // Sample the -Z face. All six faces carry different colours.
    const DWORD cube[] = {0xffff0200,0x0200001f,0x98000000,0xa00f0800,
        0x05000051,0xa00f0000,0,0,0xbf800000,0x3f800000,
        0x02000001,0x800f0001,0xa0e40000,0x03000042,0x800f0000,0x80e40001,0xa0e40800,
        0x02000001,0x800f0800,0x80e40000,0xffff};
    // Two forward calls share the register file. The callee writes r0.
    const DWORD subroutine[] = {0xffff0300,0x01000019,0xa0e41000,
        0x02000001,0x800f0800,0x80e40000,0x0000001c,0x0100001e,0xa0e41000,
        0x01000019,0xa0e41001,0x0000001c,0x0100001e,0xa0e41001,
        0x02000001,0x800f0000,0xa0e40002,0x0000001c,0xffff};
    DWORD multi[160]={0xffff0200,0x0200001f,0x80000000,0xb0030000};
    UINT n=4;
    for (UINT i=0;i<8;++i) {
        multi[n++]=0x0200001f;multi[n++]=0x90000000;multi[n++]=0xa00f0800+i;
    }
    const DWORD eighth[]={0x05000051,0xa00f0000,0x3e000000,0x3e000000,0x3e000000,0x3e000000};
    memcpy(multi+n,eighth,sizeof(eighth));n+=6;
    for (UINT i=0;i<8;++i) {
        multi[n++]=0x03000042;multi[n++]=0x800f0000+i;multi[n++]=0xb0e40000;multi[n++]=0xa0e40800+i;
        if (i) {
            multi[n++]=0x03000002;multi[n++]=0x800f0000;multi[n++]=0x80e40000;multi[n++]=0x80e40000+i;
        }
    }
    multi[n++]=0x03000005;multi[n++]=0x800f0800;multi[n++]=0x80e40000;multi[n++]=0xa0e40000;
    multi[n++]=0xffff;
    const bool multiple=which==FrameCase::mrt || which==FrameCase::mrtdepth || which==FrameCase::mrtquery;
    const DWORD *pixel = which == FrameCase::arithmetic ? arithmetic :
        which == FrameCase::flow ? flow : multiple ? mrt :
        which==FrameCase::subroutine ? subroutine : which==FrameCase::multisampler ? multi :
        (which == FrameCase::cube || which==FrameCase::cubemips) ? cube : pcode;
    FRAME_CALL(dev->CreatePixelShader(pixel,&ps.p));
    if (which == FrameCase::vertex) {
        FRAME_CALL(dev->SetVertexShader(vs.p));
        FRAME_CALL(dev->SetVertexShader(nullptr));
    }
    if (which == FrameCase::pixel) {
        FRAME_CALL(dev->SetPixelShader(ps.p));
        FRAME_CALL(dev->SetPixelShader(nullptr));
    }
    FRAME_CALL(dev->SetVertexShader(vs.p));
    FRAME_CALL(dev->SetPixelShader(ps.p));
    const float scale[] = {0.5f,0.5f,1,1};
    const float tint[] = {0,1,0,1};
    if (which == FrameCase::constants) FRAME_CALL(dev->SetPixelShaderConstantF(2,scale,1));
    FRAME_CALL(dev->SetVertexShaderConstantF(1,scale,1));
    FRAME_CALL(dev->SetPixelShaderConstantF(2,tint,1));
    if (which == FrameCase::flow) {
        const int times[] = {2,0,0,0};
        const BOOL select = TRUE;
        const float amount[] = {0,.25f,0,.5f};
        FRAME_CALL(dev->SetPixelShaderConstantI(0,times,1));
        FRAME_CALL(dev->SetPixelShaderConstantB(0,&select,1));
        FRAME_CALL(dev->SetPixelShaderConstantF(2,amount,1));
    }

    FrameObject<IDirect3DTexture9> source, texture;
    FRAME_CALL(dev->CreateTexture(2,1,1,0,D3DFMT_A8R8G8B8,D3DPOOL_SYSTEMMEM,&source.p,nullptr));
    FRAME_CALL(dev->CreateTexture(2,1,which == FrameCase::mipmap ? 0 : 1,
        which == FrameCase::mipmap ? D3DUSAGE_AUTOGENMIPMAP : 0,
        D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&texture.p,nullptr));
    D3DLOCKED_RECT lock{};
    FRAME_CALL(source->LockRect(0,&lock,nullptr,0));
    auto texels = static_cast<DWORD *>(lock.pBits);
    texels[0] = 0xff804080;
    texels[1] = 0xff80c080;
    FRAME_CALL(source->UnlockRect(0));
    if (which == FrameCase::upload || which == FrameCase::mipmap) {
        FrameObject<IDirect3DSurface9> from, to;
        FRAME_CALL(source->GetSurfaceLevel(0,&from.p));
        FRAME_CALL(texture->GetSurfaceLevel(0,&to.p));
        FRAME_CALL(dev->UpdateSurface(from.p,nullptr,to.p,nullptr));
    } else FRAME_CALL(dev->UpdateTexture(source.p,texture.p));
    FrameObject<IDirect3DCubeTexture9> cube_map;
    if (which == FrameCase::cube || which==FrameCase::cubemips) {
        FRAME_CALL(dev->CreateCubeTexture(2,which==FrameCase::cubemips ? 2 : 1,D3DUSAGE_DYNAMIC,D3DFMT_A8R8G8B8,
                                         D3DPOOL_DEFAULT,&cube_map.p,nullptr));
        for (int face=0; face<6; ++face) {
            D3DLOCKED_RECT area{};
            auto side = static_cast<D3DCUBEMAP_FACES>(face);
            FRAME_CALL(cube_map->LockRect(side,0,&area,nullptr,0));
            for (int y=0;y<2;++y) {
                auto row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(area.pBits)+area.Pitch*y);
                row[0]=row[1]=0xff000000u+(face+1)*0x1000u;
            }
            FRAME_CALL(cube_map->UnlockRect(side,0));
            if (which==FrameCase::cubemips) {
                FRAME_CALL(cube_map->LockRect(side,1,&area,nullptr,0));
                *static_cast<DWORD *>(area.pBits)=0xff000000u+(face+1)*0x110000u;
                FRAME_CALL(cube_map->UnlockRect(side,1));
            }
        }
        FRAME_CALL(dev->SetTexture(0,cube_map.p));
        if (which==FrameCase::cubemips) {
            FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MIPFILTER,D3DTEXF_POINT));
            FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MAXMIPLEVEL,1));
        }
    } else FRAME_CALL(dev->SetTexture(0,texture.p));
    if (which == FrameCase::mipmap) {
        FRAME_CALL(texture->SetAutoGenFilterType(D3DTEXF_LINEAR));
        texture->GenerateMipSubLevels();
        FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MAXMIPLEVEL,1));
    }
    FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_ADDRESSU,
        which == FrameCase::sampler ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP));
    FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MINFILTER,D3DTEXF_POINT));
    FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MAGFILTER,D3DTEXF_POINT));

    if (which==FrameCase::multisampler) {
        for (UINT i=1;i<8;++i) {
            FRAME_CALL(dev->SetTexture(i,texture.p));
            FRAME_CALL(dev->SetSamplerState(i,D3DSAMP_ADDRESSU,D3DTADDRESS_CLAMP));
        }
    }
    if (which == FrameCase::anisotropy) {
        FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MINFILTER,D3DTEXF_ANISOTROPIC));
        FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MAGFILTER,D3DTEXF_LINEAR));
        FRAME_CALL(dev->SetSamplerState(0,D3DSAMP_MAXANISOTROPY,4));
    }
    struct Vertex { float x,y,z,w,u,v; };
    const Vertex vertices[] = {{-1,1,.5f,1,1.25f,.5f},{1,1,.5f,1,1.25f,.5f},
        {-1,-1,.5f,1,1.25f,.5f},{1,-1,.5f,1,1.25f,.5f}};
    const WORD indices[] = {0,1,2,2,1,3};
    FrameObject<IDirect3DVertexBuffer9> vb;
    FrameObject<IDirect3DIndexBuffer9> ib;
    FRAME_CALL(dev->CreateVertexBuffer(sizeof(vertices),D3DUSAGE_WRITEONLY,0,D3DPOOL_SYSTEMMEM,&vb.p,nullptr));
    FRAME_CALL(dev->CreateIndexBuffer(sizeof(indices),D3DUSAGE_WRITEONLY,D3DFMT_INDEX16,D3DPOOL_SYSTEMMEM,&ib.p,nullptr));
    void *data;
    FRAME_CALL(vb->Lock(0,sizeof(vertices),&data,0));
    memcpy(data,vertices,sizeof(vertices));
    FRAME_CALL(vb->Unlock());
    FRAME_CALL(ib->Lock(0,sizeof(indices),&data,0));
    memcpy(data,indices,sizeof(indices));
    FRAME_CALL(ib->Unlock());
    if (which == FrameCase::locks) {
        FRAME_CALL(ib->Lock(sizeof(WORD),sizeof(WORD),&data,0));
        memcpy(data,indices+1,sizeof(WORD));
        FRAME_CALL(ib->Unlock());
    }
    FRAME_CALL(dev->SetIndices(ib.p));
    FRAME_CALL(dev->SetStreamSource(0,vb.p,0,sizeof(Vertex)));
    FRAME_CALL(dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE));
    FRAME_CALL(dev->SetRenderState(D3DRS_ZENABLE,TRUE));
    if (which == FrameCase::blend) {
        FRAME_CALL(dev->SetRenderState(D3DRS_ALPHABLENDENABLE,TRUE));
        FRAME_CALL(dev->SetRenderState(D3DRS_SRCBLEND,D3DBLEND_ONE));
        FRAME_CALL(dev->SetRenderState(D3DRS_DESTBLEND,D3DBLEND_ONE));
    }
    FrameObject<IDirect3DSurface9> secondary;
    if (multiple) {
        if (which==FrameCase::mrt) {
            FRAME_CALL(dev->SetDepthStencilSurface(nullptr));
            FRAME_CALL(dev->SetRenderState(D3DRS_ZENABLE,FALSE));
        }
        FRAME_CALL(dev->CreateRenderTarget(32,32,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&secondary.p,nullptr));
        FRAME_CALL(dev->SetRenderTarget(1,secondary.p));
    }
    FrameObject<IDirect3DQuery9> query;
    if (which == FrameCase::query || which==FrameCase::mrtquery) FRAME_CALL(dev->CreateQuery(D3DQUERYTYPE_OCCLUSION,&query.p));
    constexpr DWORD background = 0xff000010;
    FRAME_CALL(dev->Clear(0,nullptr,D3DCLEAR_TARGET|(which == FrameCase::mrt ? 0 : D3DCLEAR_ZBUFFER),background,
        which == FrameCase::depth ? .25f : 1.f,0));
    if (which == FrameCase::fill) FRAME_CALL(dev->ColorFill(rt.p,nullptr,0xff121212));
    if (which == FrameCase::raster) {
        RECT cut = {8,8,16,24};
        FRAME_CALL(dev->SetScissorRect(&cut));
        FRAME_CALL(dev->SetRenderState(D3DRS_SCISSORTESTENABLE,TRUE));
        FRAME_CALL(dev->SetRenderState(D3DRS_SRGBWRITEENABLE,TRUE));
    }
    FRAME_CALL(dev->BeginScene());
    if (query.p) FRAME_CALL(query->Issue(D3DISSUE_BEGIN));
    if (which == FrameCase::userdraw)
        FRAME_CALL(dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST,0,4,2,indices,D3DFMT_INDEX16,vertices,sizeof(Vertex)));
    else FRAME_CALL(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST,0,0,4,0,2));
    if (which==FrameCase::mrtdepth || which==FrameCase::mrtquery) {
        const float red[]={1,0,0,1};
        FRAME_CALL(dev->SetPixelShaderConstantF(2,red,1));
        FRAME_CALL(dev->SetRenderState(D3DRS_ZFUNC,D3DCMP_LESS));
        FRAME_CALL(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST,0,0,4,0,2));
    }
    if (query.p) FRAME_CALL(query->Issue(D3DISSUE_END));
    FRAME_CALL(dev->EndScene());
    if (query.p) {
        if (!d3d9_drain(dev.p)) return 1;
        DWORD samples=0;
        if (query->GetData(&samples,sizeof(samples),D3DGETDATA_FLUSH)!=S_OK || !samples ||
            (which==FrameCase::mrtquery && samples!=256)) return 1;
    }
    if (secondary.p) FRAME_CALL(dev->SetRenderTarget(1,nullptr));

    UINT extent = which == FrameCase::stretch ? 16 : 32;
    if (which == FrameCase::stretch) {
        FRAME_CALL(dev->CreateRenderTarget(extent,extent,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&scaled.p,nullptr));
        FRAME_CALL(dev->StretchRect(rt.p,nullptr,scaled.p,nullptr,D3DTEXF_POINT));
    }
    FRAME_CALL(dev->CreateOffscreenPlainSurface(extent,extent,D3DFMT_A8R8G8B8,D3DPOOL_SYSTEMMEM,&read.p,nullptr));
    FRAME_CALL(dev->GetRenderTargetData(secondary.p ? secondary.p : scaled.p ? scaled.p : rt.p,read.p));
    FRAME_CALL(read->LockRect(&lock,nullptr,D3DLOCK_READONLY));
    DWORD inside = which == FrameCase::depth ? background :
        which == FrameCase::sampler ? 0xff00c000 : which == FrameCase::blend ? 0xff004010 : 0xff004000;
    if (which == FrameCase::arithmetic) inside=0xff404000;
    if (which == FrameCase::flow || which == FrameCase::mipmap) inside=0xff008000;
    if (multiple || which==FrameCase::subroutine) inside=0xff00ff00;
    if (which==FrameCase::cubemips) inside=0xff660000;
    if (which==FrameCase::multisampler) inside=0xff80b080;
    if (which == FrameCase::cube) inside=0xff006000;
    if (which == FrameCase::raster) inside=0xff008900;
    const DWORD outside=which == FrameCase::fill ? 0xff121212 : background;
    unsigned wrong = 0;
    for (UINT y=0;y<extent;++y) {
        const auto row = reinterpret_cast<const DWORD *>(static_cast<const BYTE *>(lock.pBits)+y*lock.Pitch);
        for (UINT x=0;x<extent;++x) {
            bool covered = x>=extent/4 && x<3*extent/4 && y>=extent/4 && y<3*extent/4;
            if (which == FrameCase::raster && x>=16) covered=false;
            if (row[x] != (covered ? inside : outside)) ++wrong;
        }
    }
    FRAME_CALL(read->UnlockRect());
    printf("%s wrong=%u\n",name,wrong);
    return wrong != 0;
}
#undef FRAME_CALL
