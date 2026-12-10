#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3dumddi.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu/umd_protocol.h"

#ifndef OSVGPU_INTERNAL_D3D9_HAL
#define OSVGPU_INTERNAL_D3D9_HAL 0
#endif

#define CHECK(condition) do { \
    if (!(condition)) { fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } \
} while (0)

static HANDLE runtime_handle = (HANDLE)(UINT_PTR)42;
static HRESULT query_result = S_OK;
static unsigned queries;
static osvgpu_umd_adapter_info info = {
    .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC,
    .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
    .size = sizeof(info),
    .device_id = 0x26b1,
    .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR,
};

static HRESULT APIENTRY query_info(HANDLE handle, const D3DDDICB_QUERYADAPTERINFO *query)
{
    if (handle != runtime_handle || query->PrivateDriverDataSize != sizeof(info) ||
        query->pPrivateDriverData == NULL)
        return E_INVALIDARG;
    ++queries;
    if (SUCCEEDED(query_result))
        memcpy(query->pPrivateDriverData, &info, sizeof(info));
    return query_result;
}

static int check_caps(HANDLE adapter, PFND3DDDI_GETCAPS get_caps)
{
    BYTE output[sizeof(D3DCAPS9) + sizeof(UINT)];
    BYTE expected[sizeof(output)];
    UINT count;
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
#define D3D9_PROGRAMMABLE_FORMATS (FORMATOP_AUTOGENMIPMAP | FORMATOP_CUBETEXTURE | FORMATOP_SRGBWRITE)
#else
#define D3D9_PROGRAMMABLE_FORMATS 0
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
    /* What d3d9.dll requires of a fixed-function HAL (notes/d3d9-hal-caps.md),
     * and the blending the draws cover. */
    const DWORD blends = D3DPBLENDCAPS_ZERO | D3DPBLENDCAPS_ONE | D3DPBLENDCAPS_SRCCOLOR |
        D3DPBLENDCAPS_INVSRCCOLOR | D3DPBLENDCAPS_SRCALPHA | D3DPBLENDCAPS_INVSRCALPHA |
        D3DPBLENDCAPS_DESTALPHA | D3DPBLENDCAPS_INVDESTALPHA | D3DPBLENDCAPS_DESTCOLOR |
        D3DPBLENDCAPS_INVDESTCOLOR | D3DPBLENDCAPS_SRCALPHASAT | D3DPBLENDCAPS_BLENDFACTOR;
    const D3DCAPS9 implemented = {
        .DeviceType = D3DDEVTYPE_HAL,
        .Caps = 0x00000040, /* DDCAPS_BLT: notes/d3d9-windowed-present.md */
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
        .DevCaps2 = D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES,
        .StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MAGFPOINT |
            D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MAGFLINEAR,
        .TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_MIPMAP
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
        | D3DPTEXTURECAPS_VOLUMEMAP | D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_MIPCUBEMAP | D3DPTEXTURECAPS_CUBEMAP_POW2
#endif
        ,
        .MaxTextureWidth = 8192, .MaxTextureHeight = 8192, .MaxTextureAspectRatio = 8192,
        .MaxTextureBlendStages = (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? 8 : 1),
        .MaxSimultaneousTextures = (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? 8 : 1),
        .TextureOpCaps = 0x03ffffffu & /* every operation but */
            ~(D3DTEXOPCAPS_PREMODULATE | D3DTEXOPCAPS_BUMPENVMAP |
              D3DTEXOPCAPS_BUMPENVMAPLUMINANCE),
        .TextureFilterCaps =
#if OSVGPU_INTERNAL_D3D9_SHADER_FRAME
        D3DPTFILTERCAPS_MINFANISOTROPIC |
#endif
        D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
            D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR,
        .TextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
            D3DPTADDRESSCAPS_CLAMP | (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? D3DPTADDRESSCAPS_INDEPENDENTUV : 0),
        .ZCmpCaps = 0xff, /* all eight comparisons */
        .StencilCaps = 0x1ff, /* all eight operations, and two-sided */
        .AlphaCmpCaps = D3DPCMPCAPS_NEVER | D3DPCMPCAPS_LESS | D3DPCMPCAPS_EQUAL |
            D3DPCMPCAPS_LESSEQUAL | D3DPCMPCAPS_GREATER | D3DPCMPCAPS_NOTEQUAL |
            D3DPCMPCAPS_GREATEREQUAL | D3DPCMPCAPS_ALWAYS,
        .SrcBlendCaps = blends,
        .DestBlendCaps = blends,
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
    };
    const UINT operations[] = {
        FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_DISPLAYMODE | FORMATOP_3DACCELERATION |
            FORMATOP_OFFSCREENPLAIN | FORMATOP_TEXTURE | D3D9_PROGRAMMABLE_FORMATS,
        FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_OFFSCREENPLAIN | FORMATOP_TEXTURE | D3D9_PROGRAMMABLE_FORMATS,
        FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH,
        FORMATOP_TEXTURE | (OSVGPU_INTERNAL_D3D9_SHADER_FRAME ? FORMATOP_VOLUMETEXTURE : 0), FORMATOP_TEXTURE, FORMATOP_TEXTURE,
        FORMATOP_TEXTURE, FORMATOP_TEXTURE, FORMATOP_TEXTURE,
        FORMATOP_TEXTURE, FORMATOP_TEXTURE, FORMATOP_TEXTURE, FORMATOP_TEXTURE,
        FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH,
    };
#else
    const D3DCAPS9 implemented = {.DeviceType = D3DDEVTYPE_HAL};
    const UINT operations[] = {
        FORMATOP_OFFSCREEN_RENDERTARGET, FORMATOP_OFFSCREEN_RENDERTARGET,
    };
#endif
    D3DDDIARG_GETCAPS caps = {
        .Type = D3DDDICAPS_GETFORMATCOUNT,
        .pData = output,
        .DataSize = sizeof(UINT),
    };

    memset(output, 0xa5, sizeof(output));
    memset(expected, 0xa5, sizeof(expected));
    CHECK(get_caps(NULL, &caps) == E_INVALIDARG);
    CHECK(get_caps(adapter, NULL) == E_INVALIDARG);
    caps.DataSize = sizeof(UINT) - 1;
    CHECK(get_caps(adapter, &caps) == E_INVALIDARG);
    CHECK(!memcmp(output, expected, sizeof(output)));
    caps.DataSize = sizeof(UINT);
    CHECK(get_caps(adapter, &caps) == S_OK);
    memcpy(&count, output, sizeof(count));
    CHECK(count == sizeof(operations) / sizeof(operations[0]));
    CHECK(!memcmp(output + sizeof(count), expected + sizeof(count),
                  sizeof(output) - sizeof(count)));

    caps.Type = D3DDDICAPS_GETFORMATDATA;
    caps.pData = NULL;
    caps.DataSize = count * sizeof(FORMATOP);
    CHECK(get_caps(adapter, &caps) == E_INVALIDARG);
    caps.DataSize = sizeof(FORMATOP);
    CHECK(get_caps(adapter, &caps) == E_INVALIDARG);
    memset(output, 0xa5, sizeof(output));
    caps.pData = output;
    caps.DataSize = count * sizeof(FORMATOP);
    CHECK(get_caps(adapter, &caps) == S_OK);
    FORMATOP formats[sizeof(operations) / sizeof(operations[0])];
    memcpy(formats, output, sizeof(formats));
    CHECK(formats[0].Format == D3DDDIFMT_X8R8G8B8 &&
          formats[1].Format == D3DDDIFMT_A8R8G8B8);
#if OSVGPU_INTERNAL_D3D9_HAL
    CHECK(formats[2].Format == D3DDDIFMT_D24S8 && formats[13].Format == D3DDDIFMT_D16);
    CHECK(formats[3].Format == D3DDDIFMT_L8 && formats[4].Format == D3DDDIFMT_A8 &&
          formats[5].Format == D3DDDIFMT_R5G6B5);
    CHECK(formats[6].Format == D3DDDIFMT_DXT1 && formats[7].Format == D3DDDIFMT_DXT3 &&
          formats[8].Format == D3DDDIFMT_DXT5);
    CHECK(formats[9].Format == D3DDDIFMT_A1R5G5B5 && formats[10].Format == D3DDDIFMT_X1R5G5B5 &&
          formats[11].Format == D3DDDIFMT_A4R4G4B4 && formats[12].Format == D3DDDIFMT_A8L8);
#endif
    for (UINT i = 0; i < count; ++i)
        CHECK(formats[i].Operations == operations[i] &&
              !formats[i].FlipMsTypes && !formats[i].BltMsTypes &&
              !formats[i].PrivateFormatBitCount);
    CHECK(!memcmp(output + sizeof(formats), expected + sizeof(formats),
                  sizeof(output) - sizeof(formats)));

    memset(output, 0xa5, sizeof(output));
    memset(expected, 0xa5, sizeof(expected));
    caps.Type = D3DDDICAPS_GETD3D9CAPS;
    caps.DataSize = sizeof(D3DCAPS9) - 1;
    CHECK(get_caps(adapter, &caps) == E_INVALIDARG);
    caps.DataSize = sizeof(D3DCAPS9);
    caps.pInfo = &count;
    CHECK(get_caps(adapter, &caps) == E_INVALIDARG);
    caps.pInfo = NULL;
    caps.pData = NULL;
    CHECK(get_caps(adapter, &caps) == E_INVALIDARG);
    caps.pData = output;
    caps.Type = D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS;
#if OSVGPU_INTERNAL_D3D9_HAL
    DDIMULTISAMPLEQUALITYLEVELSDATA ms = {
        .Format = D3DDDIFMT_X8R8G8B8,
        .MsType = D3DDDIMULTISAMPLE_NONE,
        .QualityLevels = 99,
    };
    D3DDDIARG_GETCAPS ms_caps = {
        .Type = D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS,
        .pData = &ms,
        .DataSize = sizeof(ms) - 1,
    };
    CHECK(get_caps(adapter, &ms_caps) == E_INVALIDARG && ms.QualityLevels == 99);
    ms_caps.DataSize = sizeof(ms);
    CHECK(get_caps(adapter, &ms_caps) == S_OK && ms.QualityLevels == 1);
    CHECK(ms.Format == D3DDDIFMT_X8R8G8B8 && !ms.Flip &&
          ms.MsType == D3DDDIMULTISAMPLE_NONE);
    ms.Flip = TRUE;
    CHECK(get_caps(adapter, &ms_caps) == S_OK && ms.QualityLevels == 1);
    ms.MsType = D3DDDIMULTISAMPLE_4_SAMPLES;
    CHECK(get_caps(adapter, &ms_caps) == S_OK && ms.QualityLevels == 0);
    ms.MsType = D3DDDIMULTISAMPLE_NONE;
    ms.Format = D3DDDIFMT_D24S8;
    CHECK(get_caps(adapter, &ms_caps) == S_OK && ms.QualityLevels == 0);
    ms.Flip = FALSE;
    CHECK(get_caps(adapter, &ms_caps) == S_OK && ms.QualityLevels == 1);
#else
    CHECK(get_caps(adapter, &caps) == D3DERR_NOTAVAILABLE);
#endif
    CHECK(!memcmp(output, expected, sizeof(output)));

#if OSVGPU_INTERNAL_D3D9_HAL
    /* One query type, the event query. */
    UINT query_count = 0;
    D3DDDIQUERYTYPE query_types[2] = {0, (D3DDDIQUERYTYPE)0x5a5a};
    D3DDDIARG_GETCAPS queries = {.Type = D3DDDICAPS_GETD3DQUERYCOUNT, .pData = &query_count,
        .DataSize = sizeof(query_count)};
    CHECK(get_caps(adapter, &queries) == S_OK && query_count == 1);
    queries.Type = D3DDDICAPS_GETD3DQUERYDATA;
    queries.pData = query_types;
    queries.DataSize = sizeof(query_types[0]) - 1;
    CHECK(get_caps(adapter, &queries) == E_INVALIDARG);
    queries.DataSize = sizeof(query_types);
    CHECK(get_caps(adapter, &queries) == S_OK && query_types[0] == D3DDDIQUERYTYPE_EVENT &&
          query_types[1] == (D3DDDIQUERYTYPE)0x5a5a);
    /* With a miniport that writes GPU times, the three timestamp queries too.
     * The adapter handle is the driver's copy of the miniport's record. */
    ((osvgpu_umd_adapter_info *)adapter)->features3 |= OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET;
    queries.Type = D3DDDICAPS_GETD3DQUERYCOUNT;
    queries.pData = &query_count;
    queries.DataSize = sizeof(query_count);
    CHECK(get_caps(adapter, &queries) == S_OK && query_count == 4);
    D3DDDIQUERYTYPE all[5] = {0, 0, 0, 0, (D3DDDIQUERYTYPE)0x5a5a};
    queries.Type = D3DDDICAPS_GETD3DQUERYDATA;
    queries.pData = all;
    queries.DataSize = 4 * sizeof(all[0]) - 1;
    CHECK(get_caps(adapter, &queries) == E_INVALIDARG);
    queries.DataSize = sizeof(all);
    CHECK(get_caps(adapter, &queries) == S_OK && all[0] == D3DDDIQUERYTYPE_EVENT &&
          all[1] == D3DDDIQUERYTYPE_TIMESTAMP &&
          all[2] == D3DDDIQUERYTYPE_TIMESTAMPDISJOINT &&
          all[3] == D3DDDIQUERYTYPE_TIMESTAMPFREQ && all[4] == (D3DDDIQUERYTYPE)0x5a5a);
    /* With a miniport that counts a draw's samples, the occlusion query,
     * with or without GPU times. */
    ((osvgpu_umd_adapter_info *)adapter)->features3 |= OSVGPU_UMD_FEATURE3_COUNTED_DRAW;
    queries.Type = D3DDDICAPS_GETD3DQUERYCOUNT;
    queries.pData = &query_count;
    queries.DataSize = sizeof(query_count);
    CHECK(get_caps(adapter, &queries) == S_OK && query_count == 5);
    D3DDDIQUERYTYPE five[6] = {0, 0, 0, 0, 0, (D3DDDIQUERYTYPE)0x5a5a};
    queries.Type = D3DDDICAPS_GETD3DQUERYDATA;
    queries.pData = five;
    queries.DataSize = 5 * sizeof(five[0]) - 1;
    CHECK(get_caps(adapter, &queries) == E_INVALIDARG);
    queries.DataSize = sizeof(five);
    CHECK(get_caps(adapter, &queries) == S_OK && five[3] == D3DDDIQUERYTYPE_TIMESTAMPFREQ &&
          five[4] == D3DDDIQUERYTYPE_OCCLUSION && five[5] == (D3DDDIQUERYTYPE)0x5a5a);
    ((osvgpu_umd_adapter_info *)adapter)->features3 &= ~OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET;
    queries.Type = D3DDDICAPS_GETD3DQUERYCOUNT;
    queries.pData = &query_count;
    queries.DataSize = sizeof(query_count);
    CHECK(get_caps(adapter, &queries) == S_OK && query_count == 2);
    queries.Type = D3DDDICAPS_GETD3DQUERYDATA;
    queries.pData = query_types;
    queries.DataSize = sizeof(query_types);
    CHECK(get_caps(adapter, &queries) == S_OK && query_types[0] == D3DDDIQUERYTYPE_EVENT &&
          query_types[1] == D3DDDIQUERYTYPE_OCCLUSION);
    ((osvgpu_umd_adapter_info *)adapter)->features3 &= ~OSVGPU_UMD_FEATURE3_COUNTED_DRAW;
#else
    /* The runtime asks and accepts a refusal. */
    caps.Type = D3DDDICAPS_GETD3DQUERYCOUNT;
    CHECK(get_caps(adapter, &caps) == D3DERR_NOTAVAILABLE);
#endif
    caps.Type = D3DDDICAPS_GETGAMMARAMPCAPS;
#if OSVGPU_INTERNAL_D3D9_HAL && OSVGPU_INTERNAL_D3D9_SHADER_FRAME
    const DDIGAMMACAPS gamma = {.GammaCaps = GAMMA_CAP_RGB256x3x16};
    CHECK(get_caps(adapter, &caps) == S_OK);
    CHECK(!memcmp(output, &gamma, sizeof(gamma)));
    CHECK(!memcmp(output + sizeof(gamma), expected + sizeof(gamma),
                  sizeof(output) - sizeof(gamma)));
#else
    CHECK(get_caps(adapter, &caps) == D3DERR_NOTAVAILABLE);
    CHECK(!memcmp(output, expected, sizeof(output)));
#endif

    caps.Type = D3DDDICAPS_GETD3D9CAPS;
    CHECK(get_caps(adapter, &caps) == S_OK);
    memcpy(expected, &implemented, sizeof(implemented));
    CHECK(!memcmp(output, expected, sizeof(output)));
    memset(output, 0xa5, sizeof(output));
    caps.DataSize = sizeof(output);
    CHECK(get_caps(adapter, &caps) == S_OK);
    CHECK(!memcmp(output, expected, sizeof(output)));
#if OSVGPU_INTERNAL_D3D9_HAL
    /* Both copy operations are required for mip filtering a chain. */
    const UINT copy = OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY;
    const UINT source = OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE;
    const UINT feature_sets[] = {copy, source, copy | source};
    osvgpu_umd_adapter_info *adapter_info = adapter;
    const UINT saved_features = adapter_info->features3;
    D3DCAPS9 mip_caps = implemented;
    mip_caps.TextureFilterCaps |= D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR;
    mip_caps.RasterCaps |= D3DPRASTERCAPS_MIPMAPLODBIAS;
    for (UINT i = 0; i < sizeof(feature_sets) / sizeof(feature_sets[0]); ++i) {
        adapter_info->features3 = saved_features | feature_sets[i];
        const D3DCAPS9 *wanted = feature_sets[i] == (copy | source) ? &mip_caps : &implemented;
        memcpy(expected, wanted, sizeof(*wanted));
        memset(output, 0xa5, sizeof(output));
        CHECK(get_caps(adapter, &caps) == S_OK);
        CHECK(!memcmp(output, expected, sizeof(output)));
    }
    adapter_info->features3 = saved_features;
#endif
    return 0;
}

int main(void)
{
    HMODULE dll = LoadLibraryW(L"osvgpu-wddm-umd.dll");
    CHECK(dll != NULL);
    CHECK(GetProcAddress(dll, "OpenAdapter10"));
    CHECK(GetProcAddress(dll, "OpenAdapter10_2"));
    FARPROC proc = GetProcAddress(dll, "OpenAdapter");
    PFND3DDDI_OPENADAPTER open;
    CHECK(proc != NULL);
    _Static_assert(sizeof(open) == sizeof(proc), "export pointer ABI");
    memcpy(&open, &proc, sizeof(open));

    D3DDDI_ADAPTERCALLBACKS callbacks = {0};
    D3DDDI_ADAPTERFUNCS funcs = {0};
    D3DDDIARG_OPENADAPTER args = {
        .hAdapter = runtime_handle, .Interface = 9,
        .pAdapterCallbacks = &callbacks,
        .pAdapterFuncs = &funcs,
    };
    CHECK(open(NULL) == E_INVALIDARG);
    CHECK(open(&args) == E_INVALIDARG && queries == 0);
    callbacks.pfnQueryAdapterInfoCb = query_info;

    query_result = E_ACCESSDENIED;
    CHECK(open(&args) == E_ACCESSDENIED && queries == 1);
    query_result = S_OK;
    info.device_id = 0;
    CHECK(open(&args) == D3DERR_NOTAVAILABLE && queries == 2);
    info.device_id = 0x26b1;
    info.features = 0;
    CHECK(open(&args) == D3DERR_NOTAVAILABLE && queries == 3);
    info.features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR;
    CHECK(args.hAdapter == runtime_handle && args.DriverVersion == 0 &&
          !funcs.pfnGetCaps && !funcs.pfnCreateDevice && !funcs.pfnCloseAdapter);

    CHECK(open(&args) == S_OK && queries == 4);
    CHECK(args.hAdapter && args.hAdapter != runtime_handle);
#if OSVGPU_INTERNAL_D3D9_HAL
    CHECK(args.DriverVersion == D3D_UMD_INTERFACE_VERSION_WDDM2_0);
#else
    CHECK(args.DriverVersion == D3D_UMD_INTERFACE_VERSION);
#endif
    CHECK(funcs.pfnGetCaps && funcs.pfnCreateDevice && funcs.pfnCloseAdapter);

    CHECK(check_caps(args.hAdapter, funcs.pfnGetCaps) == 0);
    CHECK(funcs.pfnCloseAdapter(args.hAdapter) == S_OK);
    info.features = UINT32_MAX;
    args.hAdapter = runtime_handle;
    CHECK(open(&args) == S_OK && queries == 5);
    CHECK(check_caps(args.hAdapter, funcs.pfnGetCaps) == 0);
    CHECK(funcs.pfnCloseAdapter(args.hAdapter) == S_OK);
    CHECK(FreeLibrary(dll));
    printf("D3D9 OpenAdapter, format and caps negotiation passed (HAL switch %s)\n",
           OSVGPU_INTERNAL_D3D9_HAL ? "on" : "off");
    return 0;
}
