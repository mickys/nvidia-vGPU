/* D3D9 adapter discovery through the WDDM runtime callback. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3dumddi.h>
#include <string.h>
#include "osvgpu/umd_protocol.h"
#include "osvgpu_umd_d3d9_context.h"

#ifndef OSVGPU_INTERNAL_D3D9_HAL
#define OSVGPU_INTERNAL_D3D9_HAL 0
#endif

/* Only these offscreen render targets have GPU allocation and fill support.
 * With the HAL switch, X8R8G8B8 is also the 3D-accelerated display format; the
 * runtime reports no HAL without one (notes/d3d9-hal-caps.md). */
static const FORMATOP osvgpu_d3d9_formats[] = {
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
#define D3D9_PROGRAMMABLE_FORMATS (FORMATOP_AUTOGENMIPMAP | FORMATOP_CUBETEXTURE | FORMATOP_SRGBWRITE)
#else
#define D3D9_PROGRAMMABLE_FORMATS 0
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
    /* OFFSCREENPLAIN lets the application create the system-memory surface it
     * reads the back buffer into. */
    {.Format = D3DDDIFMT_X8R8G8B8, .Operations = FORMATOP_OFFSCREEN_RENDERTARGET |
        FORMATOP_DISPLAYMODE | FORMATOP_3DACCELERATION | FORMATOP_OFFSCREENPLAIN |
        FORMATOP_TEXTURE | D3D9_PROGRAMMABLE_FORMATS},
#else
    {.Format = D3DDDIFMT_X8R8G8B8, .Operations = FORMATOP_OFFSCREEN_RENDERTARGET},
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
    {.Format = D3DDDIFMT_A8R8G8B8, .Operations = FORMATOP_OFFSCREEN_RENDERTARGET |
        FORMATOP_OFFSCREENPLAIN | FORMATOP_TEXTURE | D3D9_PROGRAMMABLE_FORMATS},
    {.Format = D3DDDIFMT_D24S8, .Operations = FORMATOP_ZSTENCIL |
        FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH},
    /* Textures only. In video memory their texels are stored as B8G8R8A8. */
    {.Format = D3DDDIFMT_L8, .Operations = FORMATOP_TEXTURE | (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? FORMATOP_VOLUMETEXTURE : 0)},
    {.Format = D3DDDIFMT_A8, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_R5G6B5, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_DXT1, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_DXT3, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_DXT5, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_A1R5G5B5, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_X1R5G5B5, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_A4R4G4B4, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_A8L8, .Operations = FORMATOP_TEXTURE},
    {.Format = D3DDDIFMT_D16, .Operations = FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH},
#else
    {.Format = D3DDDIFMT_A8R8G8B8, .Operations = FORMATOP_OFFSCREEN_RENDERTARGET},
#endif
};
static const UINT osvgpu_d3d9_format_count =
    sizeof(osvgpu_d3d9_formats) / sizeof(osvgpu_d3d9_formats[0]);
#if OSVGPU_INTERNAL_D3D9_HAL
#define OSVGPU_D3D9_BLEND_CAPS (D3DPBLENDCAPS_ZERO | D3DPBLENDCAPS_ONE | \
    D3DPBLENDCAPS_SRCCOLOR | D3DPBLENDCAPS_INVSRCCOLOR | D3DPBLENDCAPS_SRCALPHA | \
    D3DPBLENDCAPS_INVSRCALPHA | D3DPBLENDCAPS_DESTALPHA | D3DPBLENDCAPS_INVDESTALPHA | \
    D3DPBLENDCAPS_DESTCOLOR | D3DPBLENDCAPS_INVDESTCOLOR | D3DPBLENDCAPS_SRCALPHASAT | \
    D3DPBLENDCAPS_BLENDFACTOR)
#endif
static const D3DCAPS9 osvgpu_d3d9_caps = {
    .DeviceType = D3DDEVTYPE_HAL,
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The least d3d9.dll accepts as a HAL: its fixed-function path (MaxStreams
     * 0, shader versions 0.0, no hardware T&L). DevCaps must not be zero, or
     * the runtime drops the first format when there is no 16 bpp mode. The
     * other values are required by its checks, not features of this driver. */
    /* The DirectDraw bit DDCAPS_BLT. Without it (and with no 16 bpp display
     * mode) d3d9.dll makes no driver surface for a windowed swap chain's front
     * buffer, and Present crashes locking it (notes/d3d9-windowed-present.md). */
    .Caps = 0x00000040,
    /* Default-pool textures the application may lock, with D3DUSAGE_DYNAMIC. */
    .Caps2 = D3DCAPS2_DYNAMICTEXTURES
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
        | D3DCAPS2_FULLSCREENGAMMA | D3DCAPS2_CANAUTOGENMIPMAP
#endif
        ,
    .DevCaps = D3DDEVCAPS_HWRASTERIZATION
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
        | D3DDEVCAPS_HWTRANSFORMANDLIGHT,
    .VertexProcessingCaps = D3DVTXPCAPS_DIRECTIONALLIGHTS | D3DVTXPCAPS_MATERIALSOURCE7,
    .MaxActiveLights = 1,
    .MaxVolumeExtent = 256,
    .VolumeTextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
        D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR,
    .VolumeTextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
        D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_INDEPENDENTUV,
    .MaxStreams = 8, .MaxStreamStride = 2048,
    .MaxPrimitiveCount = 65535, .MaxPointSize = 1.f,
    /* The runtime checks the private 0x2000 bit for a shader-model HAL. */
    .PrimitiveMiscCaps = 0x2000 | D3DPMISCCAPS_INDEPENDENTWRITEMASKS |
        D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_SEPARATEALPHABLEND | D3DPMISCCAPS_CULLNONE |
        D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW | D3DPMISCCAPS_COLORWRITEENABLE,
    .RasterCaps = D3DPRASTERCAPS_SCISSORTEST | D3DPRASTERCAPS_DEPTHBIAS | D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS,
    .ShadeCaps = D3DPSHADECAPS_ALPHAGOURAUDBLEND | D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB | D3DPSHADECAPS_FOGGOURAUD,
    .PresentationIntervals = D3DPRESENT_INTERVAL_ONE | D3DPRESENT_INTERVAL_IMMEDIATE,
    .MaxVertexBlendMatrices = 1,
#else
        ,
#endif
    /* StretchRect reads textures, and a draw samples one of them. */
    .DevCaps2 = D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES,
    /* StretchRect stretches by point sampling, on the CPU. */
    .StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MAGFPOINT |
        D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MAGFLINEAR,
    .TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_MIPMAP
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
        | D3DPTEXTURECAPS_VOLUMEMAP | D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_MIPCUBEMAP | D3DPTEXTURECAPS_CUBEMAP_POW2
#endif
        ,
    .MaxTextureWidth = OSVGPU_UMD_MAX_TEXTURE_DIMENSION,
    .MaxTextureHeight = OSVGPU_UMD_MAX_TEXTURE_DIMENSION,
    .MaxTextureAspectRatio = OSVGPU_UMD_MAX_TEXTURE_DIMENSION,
    /* The shader-frame profile compiles the complete stage cascade. */
    .MaxTextureBlendStages = (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? 8 : 1),
    .MaxSimultaneousTextures = (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? 8 : 1),
    /* Not PREMODULATE and the two bump mapping operations. */
    .TextureOpCaps = D3DTEXOPCAPS_DISABLE | D3DTEXOPCAPS_SELECTARG1 |
        D3DTEXOPCAPS_SELECTARG2 | D3DTEXOPCAPS_MODULATE | D3DTEXOPCAPS_MODULATE2X |
        D3DTEXOPCAPS_MODULATE4X | D3DTEXOPCAPS_ADD | D3DTEXOPCAPS_ADDSIGNED |
        D3DTEXOPCAPS_ADDSIGNED2X | D3DTEXOPCAPS_SUBTRACT | D3DTEXOPCAPS_ADDSMOOTH |
        D3DTEXOPCAPS_BLENDDIFFUSEALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHA |
        D3DTEXOPCAPS_BLENDFACTORALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHAPM |
        D3DTEXOPCAPS_BLENDCURRENTALPHA | D3DTEXOPCAPS_MODULATEALPHA_ADDCOLOR |
        D3DTEXOPCAPS_MODULATECOLOR_ADDALPHA | D3DTEXOPCAPS_MODULATEINVALPHA_ADDCOLOR |
        D3DTEXOPCAPS_MODULATEINVCOLOR_ADDALPHA | D3DTEXOPCAPS_DOTPRODUCT3 |
        D3DTEXOPCAPS_MULTIPLYADD | D3DTEXOPCAPS_LERP,
    .TextureFilterCaps =
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
        D3DPTFILTERCAPS_MINFANISOTROPIC |
#endif
        D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
        D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR,
    .TextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
        D3DPTADDRESSCAPS_CLAMP | (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? D3DPTADDRESSCAPS_INDEPENDENTUV : 0),
    /* The alpha test of those draws. */
    .AlphaCmpCaps = D3DPCMPCAPS_NEVER | D3DPCMPCAPS_LESS | D3DPCMPCAPS_EQUAL |
        D3DPCMPCAPS_LESSEQUAL | D3DPCMPCAPS_GREATER | D3DPCMPCAPS_NOTEQUAL |
        D3DPCMPCAPS_GREATEREQUAL | D3DPCMPCAPS_ALWAYS,
    /* The depth test of those draws. */
    .ZCmpCaps = D3DPCMPCAPS_NEVER | D3DPCMPCAPS_LESS | D3DPCMPCAPS_EQUAL |
        D3DPCMPCAPS_LESSEQUAL | D3DPCMPCAPS_GREATER | D3DPCMPCAPS_NOTEQUAL |
        D3DPCMPCAPS_GREATEREQUAL | D3DPCMPCAPS_ALWAYS,
    .StencilCaps = D3DSTENCILCAPS_KEEP | D3DSTENCILCAPS_ZERO | D3DSTENCILCAPS_REPLACE |
        D3DSTENCILCAPS_INCRSAT | D3DSTENCILCAPS_DECRSAT | D3DSTENCILCAPS_INVERT |
        D3DSTENCILCAPS_INCR | D3DSTENCILCAPS_DECR | D3DSTENCILCAPS_TWOSIDED,
    /* Alpha blending of the draws that are covered. With the blend bits of
     * PrimitiveMiscCaps set too, the runtime reported no HAL. */
    .SrcBlendCaps = OSVGPU_D3D9_BLEND_CAPS,
    .DestBlendCaps = OSVGPU_D3D9_BLEND_CAPS,
    /* Without it SetRenderTarget fails with D3DERR_NOTAVAILABLE. */
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
    .NumSimultaneousRTs = 4,
    .MaxAnisotropy = 16,
    .CubeTextureFilterCaps = D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR | D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MAGFPOINT |
        D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MAGFLINEAR,
#else
    .NumSimultaneousRTs = 1,
#endif
    .FVFCaps = (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? 8 : 1),
    .MaxVertexIndex = 0xffff,
#if !OSVGPU_INTERNAL_D3D9_SHADER_FRAME
    .VertexShaderVersion = D3DVS_VERSION(0, 0),
#endif
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
    .VertexShaderVersion = D3DVS_VERSION(3, 0),
    .MaxVertexShaderConst = 256,
    .MaxVertexShader30InstructionSlots = D3DMIN30SHADERINSTRUCTIONS,
    .VS20Caps = {.NumTemps=32,.StaticFlowControlDepth=4},
    /* Opt-in frame probe. Ordinary HAL devices retain fixed-function caps. */
    .PixelShaderVersion = D3DPS_VERSION(3, 0),
    .MaxPixelShader30InstructionSlots = D3DMIN30SHADERINSTRUCTIONS,
    .PS20Caps = {.NumTemps = 32, .StaticFlowControlDepth = 4,
                 .NumInstructionSlots = D3DMIN30SHADERINSTRUCTIONS},
#else
    .PixelShaderVersion = D3DPS_VERSION(0, 0),
#endif
#endif
};

#if OSVGPU_INTERNAL_D3D9_HAL
static BOOL osvgpu_d3d9_timestamps(HANDLE adapter)
{
    return !!(((const osvgpu_umd_adapter_info *)adapter)->features3 &
              OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET);
}

static BOOL osvgpu_d3d9_level_views(HANDLE adapter)
{
    return !!(((const osvgpu_umd_adapter_info *)adapter)->features3 &
              OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW);
}

/* Both copies that fill a chain's block-linear copy: level 0 from the whole
 * linear surface, each smaller level from its place in it. */
static BOOL osvgpu_d3d9_mip_copies(HANDLE adapter)
{
    const UINT needed = OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY |
        OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE;
    return (((const osvgpu_umd_adapter_info *)adapter)->features3 & needed) == needed;
}

static BOOL osvgpu_d3d9_occlusion(HANDLE adapter)
{
    return !!(((const osvgpu_umd_adapter_info *)adapter)->features3 &
              OSVGPU_UMD_FEATURE3_COUNTED_DRAW);
}

#define OSVGPU_D3D9_MAX_QUERY_TYPES 5u
/* The queries pfnCreateQuery accepts: the event query, with a miniport that
 * writes GPU times the three timestamp ones, and with one that counts a draw's
 * samples the occlusion query. */
static UINT osvgpu_d3d9_query_types(HANDLE adapter,
                                    D3DDDIQUERYTYPE types[OSVGPU_D3D9_MAX_QUERY_TYPES])
{
    UINT count = 0;
    types[count++] = D3DDDIQUERYTYPE_EVENT;
    if (osvgpu_d3d9_timestamps(adapter)) {
        types[count++] = D3DDDIQUERYTYPE_TIMESTAMP;
        types[count++] = D3DDDIQUERYTYPE_TIMESTAMPDISJOINT;
        types[count++] = D3DDDIQUERYTYPE_TIMESTAMPFREQ;
    }
    if (osvgpu_d3d9_occlusion(adapter))
        types[count++] = D3DDDIQUERYTYPE_OCCLUSION;
    return count;
}
#endif

#if OSVGPU_INTERNAL_D3D9_HAL
static HRESULT osvgpu_d3d9_multisample_quality(const D3DDDIARG_GETCAPS *args)
{
    DDIMULTISAMPLEQUALITYLEVELSDATA query;
    if (args->pInfo != NULL || args->pData == NULL || args->DataSize < sizeof(query))
        return E_INVALIDARG;

    memcpy(&query, args->pData, sizeof(query));
    query.QualityLevels = 0;
    for (UINT i = 0; i < osvgpu_d3d9_format_count; ++i) {
        const FORMATOP *format = &osvgpu_d3d9_formats[i];
        const UINT operations = query.Flip ? FORMATOP_DISPLAYMODE :
            FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_ZSTENCIL;
        if (format->Format == query.Format && (format->Operations & operations) &&
            query.MsType == D3DDDIMULTISAMPLE_NONE) {
            query.QualityLevels = 1;
            break;
        }
    }

    memcpy(args->pData, &query, sizeof(query));
    return S_OK;
}
#endif

static HRESULT osvgpu_d3d9_answer_caps(
    HANDLE adapter, const D3DDDIARG_GETCAPS *args)
{
    const void *data;
    UINT size;

    if (adapter == NULL || args == NULL)
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D9_HAL
    D3DCAPS9 caps;
    D3DDDIQUERYTYPE queries[OSVGPU_D3D9_MAX_QUERY_TYPES];
    const UINT query_count = osvgpu_d3d9_query_types(adapter, queries);
#endif

    switch (args->Type) {
    case D3DDDICAPS_GETFORMATCOUNT:
        data = &osvgpu_d3d9_format_count;
        size = sizeof(osvgpu_d3d9_format_count);
        break;
    case D3DDDICAPS_GETFORMATDATA:
        data = osvgpu_d3d9_formats;
        size = osvgpu_d3d9_format_count * sizeof(FORMATOP);
        break;
#if OSVGPU_INTERNAL_D3D9_HAL && OSVGPU_INTERNAL_D3D9_SHADER_FRAME
    case D3DDDICAPS_GETGAMMARAMPCAPS: {
        static const DDIGAMMACAPS gamma = {.GammaCaps = GAMMA_CAP_RGB256x3x16};
        data = &gamma;
        size = sizeof(gamma);
        break;
    }
#endif
    case D3DDDICAPS_GETD3D9CAPS:
        data = &osvgpu_d3d9_caps;
        size = sizeof(osvgpu_d3d9_caps);
#if OSVGPU_INTERNAL_D3D9_HAL
        if (osvgpu_d3d9_mip_copies(adapter)) {
            caps = osvgpu_d3d9_caps;
            caps.TextureFilterCaps |= D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR;
            caps.RasterCaps |= D3DPRASTERCAPS_MIPMAPLODBIAS;
            data = &caps;
        }
#endif
        break;
#if OSVGPU_INTERNAL_D3D9_HAL
    case D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS:
        return osvgpu_d3d9_multisample_quality(args);
    case D3DDDICAPS_GETD3DQUERYCOUNT:
        data = &query_count;
        size = sizeof(UINT);
        break;
    case D3DDDICAPS_GETD3DQUERYDATA:
        data = queries;
        size = query_count * sizeof(D3DDDIQUERYTYPE);
        break;
#endif
    default:
        return D3DERR_NOTAVAILABLE;
    }

    if (args->pInfo != NULL || args->DataSize < size ||
        (args->DataSize != 0 && args->pData == NULL))
        return E_INVALIDARG;
    if (size != 0)
        memcpy(args->pData, data, size);
    return S_OK;
}

static HRESULT APIENTRY osvgpu_d3d9_get_caps(
    HANDLE adapter, const D3DDDIARG_GETCAPS *args)
{
    const HRESULT status = osvgpu_d3d9_answer_caps(adapter, args);
    if (args)
        OSVGPU_D3D9_TRACE("D3D9GetCaps type size info status", (UINT)args->Type,
            args->DataSize, args->pInfo != NULL, (UINT)status);
    return status;
}

static HRESULT APIENTRY osvgpu_d3d9_create_device(
    HANDLE adapter, D3DDDIARG_CREATEDEVICE *args)
{
    if (adapter == NULL || args == NULL)
        return E_INVALIDARG;
    const UINT interface_version = args->Interface, version = args->Version,
        flags = args->Flags.Value;
#if OSVGPU_INTERNAL_D3D9_HAL
    const HRESULT status = osvgpu_d3d9_create_device_state(args,
        osvgpu_d3d9_timestamps(adapter), osvgpu_d3d9_occlusion(adapter),
        osvgpu_d3d9_level_views(adapter), osvgpu_d3d9_mip_copies(adapter));
#else
    const HRESULT status = osvgpu_d3d9_create_device_state(args, FALSE, FALSE, FALSE, FALSE);
#endif
    OSVGPU_D3D9_TRACE("D3D9CreateDevice interface version flags status",
        interface_version, version, flags, (UINT)status);
    (void)interface_version;
    (void)version;
    (void)flags;
    return status;
}

static HRESULT APIENTRY osvgpu_d3d9_close_adapter(HANDLE adapter)
{
    if (adapter == NULL)
        return E_INVALIDARG;
    HeapFree(GetProcessHeap(), 0, adapter);
    return S_OK;
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter(D3DDDIARG_OPENADAPTER *args)
{
    osvgpu_umd_adapter_info info = {0};
    D3DDDICB_QUERYADAPTERINFO query = {0};
    static const D3DDDI_ADAPTERFUNCS funcs = {
        .pfnGetCaps = osvgpu_d3d9_get_caps,
        .pfnCreateDevice = osvgpu_d3d9_create_device,
        .pfnCloseAdapter = osvgpu_d3d9_close_adapter,
    };
    osvgpu_umd_adapter_info *adapter;
    HRESULT status;

    if (args == NULL || args->hAdapter == NULL || args->pAdapterFuncs == NULL ||
        args->pAdapterCallbacks == NULL ||
        args->pAdapterCallbacks->pfnQueryAdapterInfoCb == NULL)
        return E_INVALIDARG;

    query.pPrivateDriverData = &info;
    query.PrivateDriverDataSize = sizeof(info);
    status = args->pAdapterCallbacks->pfnQueryAdapterInfoCb(args->hAdapter, &query);
    if (FAILED(status))
        return status;
    if (info.magic != OSVGPU_UMD_ADAPTER_INFO_MAGIC ||
        info.version != OSVGPU_UMD_ADAPTER_INFO_VERSION ||
        !osvgpu_umd_adapter_info_check_size(&info) || info.device_id != 0x26b1u ||
        (info.features & OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR) == 0)
        return D3DERR_NOTAVAILABLE;

    adapter = HeapAlloc(GetProcessHeap(), 0, sizeof(*adapter));
    if (adapter == NULL)
        return E_OUTOFMEMORY;
    *adapter = info;
    args->hAdapter = adapter;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* WDDM 2.0: from 2.1 the runtime requires pfnAcquireResource and
     * pfnReleaseResource of a device, which this one does not have. */
    args->DriverVersion = D3D_UMD_INTERFACE_VERSION_WDDM2_0;
#else
    args->DriverVersion = D3D_UMD_INTERFACE_VERSION;
#endif
    *args->pAdapterFuncs = funcs;
    return S_OK;
}
