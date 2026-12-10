/* SPDX-License-Identifier: MIT */
/* Fake <dispmprt.h> for host tests (card PT-37): the display miniport (DXGK,
 * D3DKMDT, D3DDDI) declarations src/kmd/wddm.c uses, under their WDK names.
 * Field names and meanings follow the WDK documentation. Layouts are host
 * layouts, except where the driver asserts an ABI offset (DXGK_DRIVERCAPS).
 * Flag unions declare their bits in WDK order, plus `Value`. The callbacks
 * the miniport calls are implemented by the fake stub library
 * (tests/host/fake/fakewdk.c). See tests/host/README.md. */
#ifndef OSVGPU_FAKE_DISPMPRT_H
#define OSVGPU_FAKE_DISPMPRT_H

#include "ntifs.h"

/* ---- Interface versions -------------------------------------------------- */
#define DXGKDDI_INTERFACE_VERSION_VISTA 0x1052
#define DXGKDDI_INTERFACE_VERSION_WIN7 0x2005
#define DXGKDDI_INTERFACE_VERSION_WIN8 0x300E
#define DXGKDDI_INTERFACE_VERSION_WDDM1_3 0x4002
#define DXGKDDI_INTERFACE_VERSION_WDDM2_0 0x5023
#define DXGKDDI_INTERFACE_VERSION_WDDM2_1 0x6003
#define DXGKDDI_INTERFACE_VERSION_WDDM2_2 0x700A
#define DXGKDDI_INTERFACE_VERSION_WDDM2_3 0x8001
#define DXGKDDI_INTERFACE_VERSION_WDDM2_4 0x9006
#define DXGKDDI_INTERFACE_VERSION_WDDM2_5 0xA00B
#define DXGKDDI_INTERFACE_VERSION_WDDM2_6 0xB004
#define DXGKDDI_INTERFACE_VERSION_WDDM2_7 0xC004
#define DXGKDDI_INTERFACE_VERSION_WDDM2_8 0xD001
#define DXGKDDI_INTERFACE_VERSION_WDDM2_9 0xE003
#ifndef DXGKDDI_INTERFACE_VERSION
#define DXGKDDI_INTERFACE_VERSION DXGKDDI_INTERFACE_VERSION_WDDM2_9
#endif
typedef enum _DXGK_WDDMVERSION {
    DXGKDDI_WDDMv1 = 0x1000, DXGKDDI_WDDMv1_2 = 0x1200, DXGKDDI_WDDMv1_3 = 0x1300,
    DXGKDDI_WDDMv2 = 0x2000, DXGKDDI_WDDMv2_1 = 0x2100, DXGKDDI_WDDMv2_1_5 = 0x2105,
    DXGKDDI_WDDMv2_2 = 0x2200, DXGKDDI_WDDMv2_3 = 0x2300, DXGKDDI_WDDMv2_4 = 0x2400,
    DXGKDDI_WDDMv2_5 = 0x2500, DXGKDDI_WDDMv2_6 = 0x2600, DXGKDDI_WDDMv2_7 = 0x2700,
    DXGKDDI_WDDMv2_8 = 0x2800, DXGKDDI_WDDMv2_9 = 0x2900,
} DXGK_WDDMVERSION;

/* ---- D3DDDI basics ------------------------------------------------------- */
typedef UINT D3DDDI_VIDEO_PRESENT_SOURCE_ID;
typedef UINT D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef UINT D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID;
typedef UINT D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID;
typedef UINT D3DKMDT_MONITOR_SOURCE_MODE_ID;
typedef UINT D3DKMT_HANDLE;
typedef ULONGLONG D3DGPU_VIRTUAL_ADDRESS;
typedef ULONGLONG D3DGPU_SIZE_T;
#define D3DDDI_ID_ALL 0xffffffffu
typedef enum _D3DDDIFORMAT {
    D3DDDIFMT_UNKNOWN = 0, D3DDDIFMT_R8G8B8 = 20, D3DDDIFMT_A8R8G8B8 = 21,
    D3DDDIFMT_X8R8G8B8 = 22, D3DDDIFMT_R5G6B5 = 23, D3DDDIFMT_A2B10G10R10 = 31,
    D3DDDIFMT_A8B8G8R8 = 32, D3DDDIFMT_X8B8G8R8 = 33, D3DDDIFMT_G32R32F = 115,
    D3DDDIFMT_A16B16G16R16F = 113,
    D3DDDIFMT_A32B32G32R32F = 116,
    D3DDDIFMT_DXT1 = 0x31545844, D3DDDIFMT_DXT5 = 0x35545844,
    D3DDDIFMT_VERTEXDATA = 100, D3DDDIFMT_INDEX16 = 101, D3DDDIFMT_INDEX32 = 102,
} D3DDDIFORMAT;
typedef struct _D3DDDI_RATIONAL { UINT Numerator, Denominator; } D3DDDI_RATIONAL;
typedef struct _D3DDDI_MULTISAMPLINGMETHOD { UINT NumSamples, NumQualityLevels; }
    D3DDDI_MULTISAMPLINGMETHOD;
typedef enum _D3DDDI_ROTATION { D3DDDI_ROTATION_IDENTITY = 1, D3DDDI_ROTATION_90,
    D3DDDI_ROTATION_180, D3DDDI_ROTATION_270 } D3DDDI_ROTATION;
typedef enum _D3DDDI_VIDEO_SIGNAL_SCANLINE_ORDERING { D3DDDI_VSSLO_UNINITIALIZED = 0,
    D3DDDI_VSSLO_PROGRESSIVE = 1, D3DDDI_VSSLO_INTERLACED_UPPERFIELDFIRST = 2,
    D3DDDI_VSSLO_INTERLACED_LOWERFIELDFIRST = 3, D3DDDI_VSSLO_OTHER = 255 }
    D3DDDI_VIDEO_SIGNAL_SCANLINE_ORDERING;
typedef enum _D3DDDI_FLIPINTERVAL_TYPE { D3DDDI_FLIPINTERVAL_IMMEDIATE = 0,
    D3DDDI_FLIPINTERVAL_ONE = 1 } D3DDDI_FLIPINTERVAL_TYPE;
#define D3DDDI_ALLOCATIONPRIORITY_NORMAL 0x78000000u
typedef struct _D3DDDI_PATCHLOCATIONLIST {
    UINT AllocationIndex;
    union {
        struct { UINT SlotId : 24; UINT Reserved : 8; };
        UINT Value;
    };
    UINT DriverId, AllocationOffset, PatchOffset, SplitOffset;
} D3DDDI_PATCHLOCATIONLIST;
typedef struct _D3DDDI_ALLOCATIONINFO {
    D3DKMT_HANDLE hAllocation;
    const void *pSystemMem;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    union { struct { UINT Primary : 1; UINT Stereo : 1; UINT Reserved : 30; }; UINT Value; } Flags;
} D3DDDI_ALLOCATIONINFO;
typedef struct _D3DDDI_SEGMENTPREFERENCE {
    union {
        struct { UINT SegmentId0 : 5; UINT Direction0 : 1; UINT SegmentId1 : 5;
                 UINT Direction1 : 1; UINT SegmentId2 : 5; UINT Direction2 : 1;
                 UINT SegmentId3 : 5; UINT Direction3 : 1; UINT SegmentId4 : 5;
                 UINT Direction4 : 1; UINT Reserved : 2; };
        UINT Value;
    };
} D3DDDI_SEGMENTPREFERENCE;

/* ---- D3DKMDT (display modes and VidPN) ---------------------------------- */
typedef struct _D3DKMDT_2DREGION { UINT cx, cy; } D3DKMDT_2DREGION;
typedef enum _D3DKMDT_VIDEO_SIGNAL_STANDARD { D3DKMDT_VSS_UNINITIALIZED = 0,
    D3DKMDT_VSS_OTHER = 255 } D3DKMDT_VIDEO_SIGNAL_STANDARD;
#define D3DKMDT_FREQUENCY_UNINITIALIZED 0u
typedef struct _D3DKMDT_VIDEO_SIGNAL_INFO {
    D3DKMDT_VIDEO_SIGNAL_STANDARD VideoStandard;
    D3DKMDT_2DREGION TotalSize, ActiveSize;
    D3DDDI_RATIONAL VSyncFreq, HSyncFreq;
    SIZE_T PixelRate;
    union {
        struct { UINT VSyncFreqDivider : 6; UINT HSyncFreqDivider : 6; UINT Reserved : 20; }
            AdditionalSignalInfo;
        D3DDDI_VIDEO_SIGNAL_SCANLINE_ORDERING ScanLineOrdering;
    };
} D3DKMDT_VIDEO_SIGNAL_INFO;
typedef enum _D3DKMDT_COLOR_BASIS { D3DKMDT_CB_UNINITIALIZED = 0, D3DKMDT_CB_INTENSITY = 1,
    D3DKMDT_CB_SRGB = 2, D3DKMDT_CB_SCRGB = 3 } D3DKMDT_COLOR_BASIS;
typedef struct _D3DKMDT_COLOR_COEFF_DYNAMIC_RANGES {
    UINT FirstChannel, SecondChannel, ThirdChannel, FourthChannel;
} D3DKMDT_COLOR_COEFF_DYNAMIC_RANGES;
typedef enum _D3DKMDT_PIXEL_VALUE_ACCESS_MODE { D3DKMDT_PVAM_UNINITIALIZED = 0,
    D3DKMDT_PVAM_DIRECT = 1, D3DKMDT_PVAM_PRESETPALETTE = 2 } D3DKMDT_PIXEL_VALUE_ACCESS_MODE;
typedef struct _D3DKMDT_GRAPHICS_RENDERING_FORMAT {
    D3DKMDT_2DREGION PrimSurfSize, VisibleRegionSize;
    DWORD Stride;
    D3DDDIFORMAT PixelFormat;
    D3DKMDT_COLOR_BASIS ColorBasis;
    D3DKMDT_PIXEL_VALUE_ACCESS_MODE PixelValueAccessMode;
} D3DKMDT_GRAPHICS_RENDERING_FORMAT;
typedef enum _D3DKMDT_VIDPN_SOURCE_MODE_TYPE { D3DKMDT_RMT_UNINITIALIZED = 0,
    D3DKMDT_RMT_GRAPHICS = 1, D3DKMDT_RMT_TEXT = 2 } D3DKMDT_VIDPN_SOURCE_MODE_TYPE;
typedef struct _D3DKMDT_VIDPN_SOURCE_MODE {
    D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID Id;
    D3DKMDT_VIDPN_SOURCE_MODE_TYPE Type;
    union { D3DKMDT_GRAPHICS_RENDERING_FORMAT Graphics; UINT Text; } Format;
} D3DKMDT_VIDPN_SOURCE_MODE;
typedef enum _D3DKMDT_MODE_PREFERENCE { D3DKMDT_MP_UNINITIALIZED = 0,
    D3DKMDT_MP_PREFERRED = 1, D3DKMDT_MP_NOTPREFERRED = 2 } D3DKMDT_MODE_PREFERENCE;
#define D3DKMDT_BITS_PER_COMPONENT_06 0x1u
#define D3DKMDT_BITS_PER_COMPONENT_08 0x2u
#define D3DKMDT_BITS_PER_COMPONENT_10 0x4u
typedef union _D3DKMDT_WIRE_FORMAT_AND_PREFERENCE {
    struct {
        UINT Preference : 2;
        UINT Rgb : 6; UINT YCbCr444 : 6; UINT YCbCr422 : 6; UINT YCbCr420 : 6;
        UINT Reserved : 6;
    };
    UINT Value;
} D3DKMDT_WIRE_FORMAT_AND_PREFERENCE;
typedef struct _D3DKMDT_VIDPN_TARGET_MODE {
    D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID Id;
    D3DKMDT_VIDEO_SIGNAL_INFO VideoSignalInfo;
    union {
        D3DKMDT_WIRE_FORMAT_AND_PREFERENCE WireFormatAndPreference;
        struct { UINT Preference : 2; UINT Reserved : 30; };
    };
    D3DDDI_RATIONAL MinimumVSyncFreq;
} D3DKMDT_VIDPN_TARGET_MODE;
typedef enum _D3DKMDT_MONITOR_CAPABILITIES_ORIGIN { D3DKMDT_MCO_UNINITIALIZED = 0,
    D3DKMDT_MCO_DEFAULTMONITORPROFILE = 1, D3DKMDT_MCO_MONITORDESCRIPTOR = 2,
    D3DKMDT_MCO_MONITORDESCRIPTOR_REGISTRYOVERRIDE = 3, D3DKMDT_MCO_SPECIFICCAP_REGISTRYOVERRIDE = 4,
    D3DKMDT_MCO_DRIVER = 5 } D3DKMDT_MONITOR_CAPABILITIES_ORIGIN;
typedef struct _D3DKMDT_MONITOR_SOURCE_MODE {
    D3DKMDT_MONITOR_SOURCE_MODE_ID Id;
    D3DKMDT_VIDEO_SIGNAL_INFO VideoSignalInfo;
    D3DKMDT_COLOR_BASIS ColorBasis;
    D3DKMDT_COLOR_COEFF_DYNAMIC_RANGES ColorCoeffDynamicRanges;
    D3DKMDT_MONITOR_CAPABILITIES_ORIGIN Origin;
    D3DKMDT_MODE_PREFERENCE Preference;
} D3DKMDT_MONITOR_SOURCE_MODE;
typedef enum _D3DKMDT_VIDPN_PRESENT_PATH_IMPORTANCE { D3DKMDT_VPPI_UNINITIALIZED = 0,
    D3DKMDT_VPPI_PRIMARY = 1, D3DKMDT_VPPI_SECONDARY = 2 } D3DKMDT_VIDPN_PRESENT_PATH_IMPORTANCE;
typedef enum _D3DKMDT_VIDPN_PRESENT_PATH_SCALING { D3DKMDT_VPPS_UNINITIALIZED = 0,
    D3DKMDT_VPPS_IDENTITY = 1, D3DKMDT_VPPS_CENTERED = 2, D3DKMDT_VPPS_STRETCHED = 3,
    D3DKMDT_VPPS_UNPINNED = 254, D3DKMDT_VPPS_NOTSPECIFIED = 255 }
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING;
typedef enum _D3DKMDT_VIDPN_PRESENT_PATH_ROTATION { D3DKMDT_VPPR_UNINITIALIZED = 0,
    D3DKMDT_VPPR_IDENTITY = 1, D3DKMDT_VPPR_ROTATE90 = 2, D3DKMDT_VPPR_ROTATE180 = 3,
    D3DKMDT_VPPR_ROTATE270 = 4, D3DKMDT_VPPR_UNPINNED = 254, D3DKMDT_VPPR_NOTSPECIFIED = 255 }
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION;
typedef struct _D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION {
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling;
    struct { UINT Identity : 1, Centered : 1, Stretched : 1, AspectRatioCenteredMax : 1,
             Custom : 1; } ScalingSupport;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;
    struct { UINT Identity : 1, Rotate90 : 1, Rotate180 : 1, Rotate270 : 1, Offset0 : 1,
             Offset90 : 1, Offset180 : 1, Offset270 : 1; } RotationSupport;
} D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION;
typedef enum _D3DKMDT_VIDPN_PRESENT_PATH_CONTENT { D3DKMDT_VPPC_UNINITIALIZED = 0,
    D3DKMDT_VPPC_GRAPHICS = 1, D3DKMDT_VPPC_VIDEO = 2, D3DKMDT_VPPC_NOTSPECIFIED = 255 }
    D3DKMDT_VIDPN_PRESENT_PATH_CONTENT;
typedef enum _D3DKMDT_VIDPN_PRESENT_PATH_COPYPROTECTION_TYPE { D3DKMDT_VPPMT_UNINITIALIZED = 0,
    D3DKMDT_VPPMT_NOPROTECTION = 1 } D3DKMDT_VIDPN_PRESENT_PATH_COPYPROTECTION_TYPE;
typedef struct _D3DKMDT_VIDPN_PRESENT_PATH_COPYPROTECTION {
    D3DKMDT_VIDPN_PRESENT_PATH_COPYPROTECTION_TYPE CopyProtectionType;
    UINT APSTriggerBits;
    BYTE OEMCopyProtection[256];
    struct { UINT NoProtection : 1, MacroVisionApsTrigger : 1, MacroVisionFull : 1,
             Reserved : 29; } CopyProtectionSupport;
} D3DKMDT_VIDPN_PRESENT_PATH_COPYPROTECTION;
enum { D3DDDI_GAMMARAMP_DEFAULT=1, D3DDDI_GAMMARAMP_RGB256x3x16=2 };
typedef struct { USHORT Red[256],Green[256],Blue[256]; } D3DDDI_GAMMA_RAMP_RGB256x3x16;
typedef struct _D3DKMDT_GAMMA_RAMP { UINT Type; SIZE_T DataSize; union {
    PVOID pRaw; D3DDDI_GAMMA_RAMP_RGB256x3x16 *pRgb256x3x16;
} Data; } D3DKMDT_GAMMA_RAMP;
typedef struct _D3DKMDT_VIDPN_PRESENT_PATH {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    D3DDDI_VIDEO_PRESENT_TARGET_ID VidPnTargetId;
    D3DKMDT_VIDPN_PRESENT_PATH_IMPORTANCE ImportanceOrdinal;
    D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION ContentTransformation;
    D3DKMDT_2DREGION VisibleFromActiveTLOffset, VisibleFromActiveBROffset;
    D3DKMDT_COLOR_BASIS VidPnTargetColorBasis;
    D3DKMDT_COLOR_COEFF_DYNAMIC_RANGES VidPnTargetColorCoeffDynamicRanges;
    D3DKMDT_VIDPN_PRESENT_PATH_CONTENT Content;
    D3DKMDT_VIDPN_PRESENT_PATH_COPYPROTECTION CopyProtection;
    D3DKMDT_GAMMA_RAMP GammaRamp;
} D3DKMDT_VIDPN_PRESENT_PATH;
typedef enum _D3DKMDT_ENUMCOFUNCMODALITY_PIVOT_TYPE { D3DKMDT_EPT_UNINITIALIZED = 0,
    D3DKMDT_EPT_VIDPNSOURCE = 1, D3DKMDT_EPT_VIDPNTARGET = 2, D3DKMDT_EPT_SCALING = 3,
    D3DKMDT_EPT_ROTATION = 4, D3DKMDT_EPT_NOPIVOT = 5 } D3DKMDT_ENUMCOFUNCMODALITY_PIVOT_TYPE;
typedef enum _D3DKMDT_MONITOR_ORIENTATION_AWARENESS { D3DKMDT_MOA_UNINITIALIZED = 0,
    D3DKMDT_MOA_NONE = 1, D3DKMDT_MOA_POLLED = 2, D3DKMDT_MOA_INTERRUPTIBLE = 3 }
    D3DKMDT_MONITOR_ORIENTATION_AWARENESS;
typedef enum _D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY { D3DKMDT_VOT_UNINITIALIZED = -2,
    D3DKMDT_VOT_OTHER = -1, D3DKMDT_VOT_HD15 = 0 } D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY;
typedef enum _D3DKMDT_MONITOR_CONNECTIVITY_CHECKS { D3DKMDT_MCC_UNINITIALIZED = 0,
    D3DKMDT_MCC_IGNORE = 1, D3DKMDT_MCC_ENFORCE = 2 } D3DKMDT_MONITOR_CONNECTIVITY_CHECKS;
typedef enum _D3DKMDT_STANDARDALLOCATION_TYPE {
    D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE = 1,
    D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE = 2,
    D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE = 3,
    D3DKMDT_STANDARDALLOCATION_GDISURFACE = 4,
    D3DKMDT_STANDARDALLOCATION_VGPU = 5,
} D3DKMDT_STANDARDALLOCATION_TYPE;
typedef enum _D3DKMDT_GDISURFACETYPE { D3DKMDT_GDISURFACE_INVALID = 0,
    D3DKMDT_GDISURFACE_TEXTURE = 1, D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE = 2,
    D3DKMDT_GDISURFACE_STAGING = 3, D3DKMDT_GDISURFACE_LOOKUPTABLE = 4,
    D3DKMDT_GDISURFACE_EXISTINGSYSMEM = 5, D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE = 6,
    D3DKMDT_GDISURFACE_TEXTURE_CROSSADAPTER = 7,
    D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER = 8 } D3DKMDT_GDISURFACETYPE;
typedef struct _D3DKMDT_SHAREDPRIMARYSURFACEDATA {
    UINT Width, Height;
    D3DDDIFORMAT Format;
    D3DDDI_RATIONAL RefreshRate;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
} D3DKMDT_SHAREDPRIMARYSURFACEDATA;
typedef struct _D3DKMDT_SHADOWSURFACEDATA {
    UINT Width, Height;
    D3DDDIFORMAT Format;
    UINT Pitch;
} D3DKMDT_SHADOWSURFACEDATA;
typedef D3DKMDT_SHADOWSURFACEDATA D3DKMDT_STAGINGSURFACEDATA;
typedef struct _D3DKMDT_GDISURFACEDATA {
    UINT Width, Height;
    D3DDDIFORMAT Format;
    D3DKMDT_GDISURFACETYPE Type;
    UINT Flags;
    UINT Pitch;
} D3DKMDT_GDISURFACEDATA;
typedef struct _D3DKMDT_VIDPN_HW_CAPABILITY {
    UINT DriverRotation : 1, DriverScaling : 1, DriverCloning : 1, DriverColorConvert : 1,
         DriverLinkedAdapaterOutput : 1, DriverRemoteDisplay : 1, Reserved : 26;
} D3DKMDT_VIDPN_HW_CAPABILITY;
typedef struct _D3DKMDT_PALETTEDATA { BYTE Blue, Green, Red, Unused; } D3DKMDT_PALETTEDATA;
typedef struct _FAKE_VIDPN *D3DKMDT_HVIDPN;
typedef struct _FAKE_VIDPN_TOPOLOGY *D3DKMDT_HVIDPNTOPOLOGY;
typedef struct _FAKE_SOURCE_MODE_SET *D3DKMDT_HVIDPNSOURCEMODESET;
typedef struct _FAKE_TARGET_MODE_SET *D3DKMDT_HVIDPNTARGETMODESET;
typedef struct _FAKE_MONITOR_SOURCE_MODE_SET *D3DKMDT_HMONITORSOURCEMODESET;

/* ---- VidPN interfaces (implemented by the fake) ------------------------- */
typedef struct _DXGK_VIDPNTOPOLOGY_INTERFACE {
    NTSTATUS (APIENTRY *pfnGetNumPaths)(D3DKMDT_HVIDPNTOPOLOGY, SIZE_T *);
    NTSTATUS (APIENTRY *pfnGetNumPathsFromSource)(D3DKMDT_HVIDPNTOPOLOGY,
        D3DDDI_VIDEO_PRESENT_SOURCE_ID, SIZE_T *);
    NTSTATUS (APIENTRY *pfnEnumPathTargetsFromSource)(D3DKMDT_HVIDPNTOPOLOGY,
        D3DDDI_VIDEO_PRESENT_SOURCE_ID, SIZE_T, D3DDDI_VIDEO_PRESENT_TARGET_ID *);
    NTSTATUS (APIENTRY *pfnGetPathSourceFromTarget)(D3DKMDT_HVIDPNTOPOLOGY,
        D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DDDI_VIDEO_PRESENT_SOURCE_ID *);
    NTSTATUS (APIENTRY *pfnAcquirePathInfo)(D3DKMDT_HVIDPNTOPOLOGY,
        D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DDDI_VIDEO_PRESENT_TARGET_ID,
        const D3DKMDT_VIDPN_PRESENT_PATH **);
    NTSTATUS (APIENTRY *pfnAcquireFirstPathInfo)(D3DKMDT_HVIDPNTOPOLOGY,
        const D3DKMDT_VIDPN_PRESENT_PATH **);
    NTSTATUS (APIENTRY *pfnAcquireNextPathInfo)(D3DKMDT_HVIDPNTOPOLOGY,
        const D3DKMDT_VIDPN_PRESENT_PATH *, const D3DKMDT_VIDPN_PRESENT_PATH **);
    NTSTATUS (APIENTRY *pfnUpdatePathSupportInfo)(D3DKMDT_HVIDPNTOPOLOGY,
        const D3DKMDT_VIDPN_PRESENT_PATH *);
    NTSTATUS (APIENTRY *pfnReleasePathInfo)(D3DKMDT_HVIDPNTOPOLOGY,
        const D3DKMDT_VIDPN_PRESENT_PATH *);
    NTSTATUS (APIENTRY *pfnCreateNewPathInfo)(D3DKMDT_HVIDPNTOPOLOGY,
        D3DKMDT_VIDPN_PRESENT_PATH **);
    NTSTATUS (APIENTRY *pfnAddPath)(D3DKMDT_HVIDPNTOPOLOGY, D3DKMDT_VIDPN_PRESENT_PATH *);
    NTSTATUS (APIENTRY *pfnRemovePath)(D3DKMDT_HVIDPNTOPOLOGY, D3DDDI_VIDEO_PRESENT_SOURCE_ID,
        D3DDDI_VIDEO_PRESENT_TARGET_ID);
} DXGK_VIDPNTOPOLOGY_INTERFACE;
typedef struct _DXGK_VIDPNSOURCEMODESET_INTERFACE {
    NTSTATUS (APIENTRY *pfnGetNumModes)(D3DKMDT_HVIDPNSOURCEMODESET, SIZE_T *);
    NTSTATUS (APIENTRY *pfnAcquireFirstModeInfo)(D3DKMDT_HVIDPNSOURCEMODESET,
        const D3DKMDT_VIDPN_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnAcquireNextModeInfo)(D3DKMDT_HVIDPNSOURCEMODESET,
        const D3DKMDT_VIDPN_SOURCE_MODE *, const D3DKMDT_VIDPN_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnAcquirePinnedModeInfo)(D3DKMDT_HVIDPNSOURCEMODESET,
        const D3DKMDT_VIDPN_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnReleaseModeInfo)(D3DKMDT_HVIDPNSOURCEMODESET,
        const D3DKMDT_VIDPN_SOURCE_MODE *);
    NTSTATUS (APIENTRY *pfnCreateNewModeInfo)(D3DKMDT_HVIDPNSOURCEMODESET,
        D3DKMDT_VIDPN_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnAddMode)(D3DKMDT_HVIDPNSOURCEMODESET, D3DKMDT_VIDPN_SOURCE_MODE *);
    NTSTATUS (APIENTRY *pfnPinMode)(D3DKMDT_HVIDPNSOURCEMODESET,
        D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID);
} DXGK_VIDPNSOURCEMODESET_INTERFACE;
typedef struct _DXGK_VIDPNTARGETMODESET_INTERFACE {
    NTSTATUS (APIENTRY *pfnGetNumModes)(D3DKMDT_HVIDPNTARGETMODESET, SIZE_T *);
    NTSTATUS (APIENTRY *pfnAcquireFirstModeInfo)(D3DKMDT_HVIDPNTARGETMODESET,
        const D3DKMDT_VIDPN_TARGET_MODE **);
    NTSTATUS (APIENTRY *pfnAcquireNextModeInfo)(D3DKMDT_HVIDPNTARGETMODESET,
        const D3DKMDT_VIDPN_TARGET_MODE *, const D3DKMDT_VIDPN_TARGET_MODE **);
    NTSTATUS (APIENTRY *pfnAcquirePinnedModeInfo)(D3DKMDT_HVIDPNTARGETMODESET,
        const D3DKMDT_VIDPN_TARGET_MODE **);
    NTSTATUS (APIENTRY *pfnReleaseModeInfo)(D3DKMDT_HVIDPNTARGETMODESET,
        const D3DKMDT_VIDPN_TARGET_MODE *);
    NTSTATUS (APIENTRY *pfnCreateNewModeInfo)(D3DKMDT_HVIDPNTARGETMODESET,
        D3DKMDT_VIDPN_TARGET_MODE **);
    NTSTATUS (APIENTRY *pfnAddMode)(D3DKMDT_HVIDPNTARGETMODESET, D3DKMDT_VIDPN_TARGET_MODE *);
    NTSTATUS (APIENTRY *pfnPinMode)(D3DKMDT_HVIDPNTARGETMODESET,
        D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID);
} DXGK_VIDPNTARGETMODESET_INTERFACE;
typedef struct _DXGK_MONITORSOURCEMODESET_INTERFACE {
    NTSTATUS (APIENTRY *pfnGetNumModes)(D3DKMDT_HMONITORSOURCEMODESET, SIZE_T *);
    NTSTATUS (APIENTRY *pfnAcquirePreferredModeInfo)(D3DKMDT_HMONITORSOURCEMODESET,
        const D3DKMDT_MONITOR_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnAcquireFirstModeInfo)(D3DKMDT_HMONITORSOURCEMODESET,
        const D3DKMDT_MONITOR_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnAcquireNextModeInfo)(D3DKMDT_HMONITORSOURCEMODESET,
        const D3DKMDT_MONITOR_SOURCE_MODE *, const D3DKMDT_MONITOR_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnCreateNewModeInfo)(D3DKMDT_HMONITORSOURCEMODESET,
        D3DKMDT_MONITOR_SOURCE_MODE **);
    NTSTATUS (APIENTRY *pfnAddMode)(D3DKMDT_HMONITORSOURCEMODESET, D3DKMDT_MONITOR_SOURCE_MODE *);
    NTSTATUS (APIENTRY *pfnReleaseModeInfo)(D3DKMDT_HMONITORSOURCEMODESET,
        const D3DKMDT_MONITOR_SOURCE_MODE *);
} DXGK_MONITORSOURCEMODESET_INTERFACE;
typedef enum _DXGK_VIDPN_INTERFACE_VERSION { DXGK_VIDPN_INTERFACE_VERSION_UNINITIALIZED = 0,
    DXGK_VIDPN_INTERFACE_VERSION_V1 = 1, DXGK_VIDPN_INTERFACE_VERSION_V2 = 2 }
    DXGK_VIDPN_INTERFACE_VERSION;
typedef struct _DXGK_VIDPN_INTERFACE {
    DXGK_VIDPN_INTERFACE_VERSION Version;
    NTSTATUS (APIENTRY *pfnGetTopology)(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNTOPOLOGY *,
        const DXGK_VIDPNTOPOLOGY_INTERFACE **);
    NTSTATUS (APIENTRY *pfnAcquireSourceModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID,
        D3DKMDT_HVIDPNSOURCEMODESET *, const DXGK_VIDPNSOURCEMODESET_INTERFACE **);
    NTSTATUS (APIENTRY *pfnReleaseSourceModeSet)(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNSOURCEMODESET);
    NTSTATUS (APIENTRY *pfnCreateNewSourceModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID,
        D3DKMDT_HVIDPNSOURCEMODESET *, const DXGK_VIDPNSOURCEMODESET_INTERFACE **);
    NTSTATUS (APIENTRY *pfnAssignSourceModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID,
        D3DKMDT_HVIDPNSOURCEMODESET);
    NTSTATUS (APIENTRY *pfnAssignMultisamplingMethodSet)(D3DKMDT_HVIDPN,
        D3DDDI_VIDEO_PRESENT_SOURCE_ID, SIZE_T, const void *);
    NTSTATUS (APIENTRY *pfnAcquireTargetModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID,
        D3DKMDT_HVIDPNTARGETMODESET *, const DXGK_VIDPNTARGETMODESET_INTERFACE **);
    NTSTATUS (APIENTRY *pfnReleaseTargetModeSet)(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNTARGETMODESET);
    NTSTATUS (APIENTRY *pfnCreateNewTargetModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID,
        D3DKMDT_HVIDPNTARGETMODESET *, const DXGK_VIDPNTARGETMODESET_INTERFACE **);
    NTSTATUS (APIENTRY *pfnAssignTargetModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID,
        D3DKMDT_HVIDPNTARGETMODESET);
} DXGK_VIDPN_INTERFACE;

/* ---- Device start, children, display information ---------------------- */
typedef struct _DXGK_START_INFO {
    ULONG RequiredDmaQueueEntry;
    GUID AdapterGuid;
    LUID AdapterLuid;
} DXGK_START_INFO, *PDXGK_START_INFO;
typedef struct _DXGK_DEVICE_INFO {
    PVOID MiniportDeviceContext;
    PDEVICE_OBJECT PhysicalDeviceObject;
    UNICODE_STRING DeviceRegistryPath;
    PCM_RESOURCE_LIST TranslatedResourceList;
    LARGE_INTEGER SystemMemorySize, HighestPhysicalAddress, AgpApertureBase;
    SIZE_T AgpApertureSize;
    ULONG DockingState;
} DXGK_DEVICE_INFO, *PDXGK_DEVICE_INFO;
typedef enum _DXGK_CHILD_DEVICE_TYPE { TypeUninitialized, TypeVideoOutput, TypeOther,
    TypeIntegratedDisplay } DXGK_CHILD_DEVICE_TYPE;
typedef enum _DXGK_CHILD_DEVICE_HPD_AWARENESS { HpdAwarenessUninitialized = 0,
    HpdAwarenessAlwaysConnected = 1, HpdAwarenessNone = 2, HpdAwarenessPolled = 3,
    HpdAwarenessInterruptible = 4 } DXGK_CHILD_DEVICE_HPD_AWARENESS;
typedef struct _DXGK_VIDEO_OUTPUT_CAPABILITIES {
    D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY InterfaceTechnology;
    D3DKMDT_MONITOR_ORIENTATION_AWARENESS MonitorOrientationAwareness;
    BOOLEAN SupportsSdtvModes;
} DXGK_VIDEO_OUTPUT_CAPABILITIES;
typedef struct _DXGK_CHILD_CAPABILITIES {
    union {
        DXGK_VIDEO_OUTPUT_CAPABILITIES VideoOutput;
        struct { UINT MustBeZero; } Other;
    } Type;
    DXGK_CHILD_DEVICE_HPD_AWARENESS HpdAwareness;
} DXGK_CHILD_CAPABILITIES;
typedef struct _DXGK_CHILD_DESCRIPTOR {
    DXGK_CHILD_DEVICE_TYPE ChildDeviceType;
    DXGK_CHILD_CAPABILITIES ChildCapabilities;
    ULONG AcpiUid, ChildUid;
} DXGK_CHILD_DESCRIPTOR, *PDXGK_CHILD_DESCRIPTOR;
typedef enum _DXGK_CHILD_STATUS_TYPE { StatusUninitialized, StatusConnection, StatusRotation,
    StatusMiracast } DXGK_CHILD_STATUS_TYPE;
typedef struct _DXGK_CHILD_STATUS {
    DXGK_CHILD_STATUS_TYPE Type;
    ULONG ChildUid;
    union {
        struct { BOOLEAN Connected; } HotPlug;
        struct { UCHAR Angle; } Rotation;
        struct { BOOLEAN Connected; UINT MiracastMonitorType; } Miracast;
    };
} DXGK_CHILD_STATUS, *PDXGK_CHILD_STATUS, *INOUT_PDXGK_CHILD_STATUS;
typedef struct _DXGK_DEVICE_DESCRIPTOR {
    ULONG DescriptorOffset, DescriptorLength;
    PVOID DescriptorBuffer;
} DXGK_DEVICE_DESCRIPTOR, *PDXGK_DEVICE_DESCRIPTOR, *INOUT_PDXGK_DEVICE_DESCRIPTOR;
typedef struct _DXGK_DISPLAY_INFORMATION {
    UINT Width, Height, Pitch;
    D3DDDIFORMAT ColorFormat;
    PHYSICAL_ADDRESS PhysicAddress;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    ULONG AcpiId;
} DXGK_DISPLAY_INFORMATION, *PDXGK_DISPLAY_INFORMATION;
typedef struct _DISPLAY_ADAPTER_HW_ID { WCHAR data[1]; } DISPLAY_ADAPTER_HW_ID;
typedef struct _DXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS {
    union { struct { UINT Reset : 1; UINT Reserved : 31; }; UINT Value; };
} DXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS, *PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS;

/* ---- Interfaces queried through DxgkDdiQueryInterface ------------------- */
typedef void (*PINTERFACE_REFERENCE)(PVOID context);
typedef void (*PINTERFACE_DEREFERENCE)(PVOID context);
typedef struct _INTERFACE {
    USHORT Size, Version;
    PVOID Context;
    PINTERFACE_REFERENCE InterfaceReference;
    PINTERFACE_DEREFERENCE InterfaceDereference;
} INTERFACE, *PINTERFACE;
typedef struct _QUERY_INTERFACE {
    const GUID *InterfaceType;
    USHORT Size, Version;
    PINTERFACE Interface;
    PVOID InterfaceSpecificData;
    ULONG DeviceUid;
} QUERY_INTERFACE, *PQUERY_INTERFACE, *IN_PQUERY_INTERFACE;
#define DXGK_MIPI_DSI_INTERFACE_VERSION_1 1
typedef struct _DXGK_DSI_CAPS { UCHAR DSITypeMajor; } DXGK_DSI_CAPS, *PDXGK_DSI_CAPS;
typedef struct _DXGK_DSI_TRANSMISSION {
    UINT TotalBufferSize;
    UCHAR PacketCount, FailedPacket;
    struct { USHORT TransmissionMode : 2, ReportMipiErrors : 1, ClearMipiErrors : 1,
             SecondaryPort : 1, ManufacturingMode : 1, Reserved : 10; };
    USHORT ReadWordCount, FinalCommandExtraPayload, MipiErrors, HostErrors;
    PVOID Packets;
} DXGK_DSI_TRANSMISSION, *PDXGK_DSI_TRANSMISSION;
#define DXGK_DSI_INVALID_PACKET_INDEX 0xffu
#define DXGK_HOST_DSI_DEVICE_NOT_READY 0x1u
typedef struct _DXGK_DSI_RESET {
    UINT Flags;
    union { struct { UINT MipiErrors : 16, ResetFailed : 1, NeedModeSet : 1; }; UINT Results; };
} DXGK_DSI_RESET, *PDXGK_DSI_RESET;
typedef struct _DXGK_MIPI_DSI_INTERFACE {
    USHORT Size, Version;
    PVOID Context;
    PINTERFACE_REFERENCE InterfaceReference;
    PINTERFACE_DEREFERENCE InterfaceDereference;
    NTSTATUS (APIENTRY *DxgkDdiDsiCaps)(PVOID, ULONG, PDXGK_DSI_CAPS);
    NTSTATUS (APIENTRY *DxgkDdiDsiTransmission)(PVOID, ULONG, PDXGK_DSI_TRANSMISSION);
    NTSTATUS (APIENTRY *DxgkDdiDsiReset)(PVOID, ULONG, PDXGK_DSI_RESET);
} DXGK_MIPI_DSI_INTERFACE;
typedef struct _VIDEO_REQUEST_PACKET {
    ULONG IoControlCode;
    PVOID StatusBlock;
    PVOID InputBuffer;
    ULONG InputBufferLength;
    PVOID OutputBuffer;
    ULONG OutputBufferLength;
} VIDEO_REQUEST_PACKET, *PVIDEO_REQUEST_PACKET, *IN_PVIDEO_REQUEST_PACKET;
typedef enum _DXGK_EVENT_TYPE { DxgkUndefinedEvent, DxgkAcpiEvent, DxgkPowerStateEvent,
    DxgkDockingEvent, DxgkChainedAcpiEvent } DXGK_EVENT_TYPE, IN_DXGK_EVENT_TYPE;

/* ---- Interrupts and callbacks -------------------------------------------- */
typedef enum _DXGK_INTERRUPT_TYPE {
    DXGK_INTERRUPT_DMA_COMPLETED = 1, DXGK_INTERRUPT_DMA_PREEMPTED = 2,
    DXGK_INTERRUPT_DMA_FAULTED = 3, DXGK_INTERRUPT_CRTC_VSYNC = 4,
    DXGK_INTERRUPT_DISPLAYONLY_VSYNC = 5, DXGK_INTERRUPT_GPU_ENGINE_TIMEOUT = 17,
} DXGK_INTERRUPT_TYPE;
typedef const DXGK_INTERRUPT_TYPE IN_CONST_DXGK_INTERRUPT_TYPE;
typedef enum _DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID {
    DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID_COMPLETE = 0,
    DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID_FAILED = 1,
} DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID;
typedef struct _DXGKARGCB_PRESENT_DISPLAYONLY_PROGRESS {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID ProgressId;
} DXGKARGCB_PRESENT_DISPLAYONLY_PROGRESS;
typedef struct _DXGKARGCB_NOTIFY_INTERRUPT_DATA {
    DXGK_INTERRUPT_TYPE InterruptType;
    union {
        struct { UINT SubmissionFenceId, NodeOrdinal, EngineOrdinal; } DmaCompleted;
        struct { UINT PreemptionFenceId, LastCompletedFenceId, NodeOrdinal, EngineOrdinal; }
            DmaPreempted;
        struct { UINT FaultedFenceId; NTSTATUS Status; UINT NodeOrdinal, EngineOrdinal; }
            DmaFaulted;
        struct { D3DDDI_VIDEO_PRESENT_TARGET_ID VidPnTargetId; PHYSICAL_ADDRESS PhysicalAddress;
                 UINT PhysicalAdapterMask; } CrtcVsync;
        struct { UINT NodeOrdinal, EngineOrdinal; } GpuEngineTimeout;
        DXGKARGCB_PRESENT_DISPLAYONLY_PROGRESS DisplayOnlyPresentProgress;
        struct { UINT Reserved[16]; } Reserved;
    };
    union { struct { UINT ValidPhysicalAdapterMask : 1; UINT HsyncInterrupt : 1;
                     UINT Reserved : 30; }; UINT Value; } Flags;
} DXGKARGCB_NOTIFY_INTERRUPT_DATA;
typedef enum _DXGK_HANDLE_TYPE { DXGK_HANDLE_ALLOCATION = 1, DXGK_HANDLE_RESOURCE = 2 }
    DXGK_HANDLE_TYPE;
typedef struct _DXGKARGCB_GETHANDLEDATA {
    D3DKMT_HANDLE hObject;
    DXGK_HANDLE_TYPE Type;
    union { struct { UINT DeviceSpecific : 1; UINT Reserved : 31; }; UINT Value; } Flags;
} DXGKARGCB_GETHANDLEDATA;
typedef HANDLE DXGKARG_RELEASE_HANDLE, *PDXGKARG_RELEASE_HANDLE;
typedef struct _DXGKARGCB_RELEASEHANDLEDATA {
    DXGKARG_RELEASE_HANDLE ReleaseHandle;
    DXGK_HANDLE_TYPE Type;
} DXGKARGCB_RELEASEHANDLEDATA;
#define DXGK_WHICHSPACE_CONFIG 0u
typedef BOOLEAN (APIENTRY *PKSYNCHRONIZE_ROUTINE)(PVOID context);
typedef void (APIENTRY *DXGKCB_LOG_ETW_EVENT)(const GUID *EventGuid, UCHAR Type,
    USHORT EventBufferSize, PVOID EventBuffer);

typedef struct _DXGKRNL_INTERFACE {
    ULONG Size, Version;
    HANDLE DeviceHandle;
    NTSTATUS (APIENTRY *DxgkCbGetDeviceInformation)(HANDLE, PDXGK_DEVICE_INFO);
    BOOLEAN (APIENTRY *DxgkCbQueueDpc)(HANDLE);
    NTSTATUS (APIENTRY *DxgkCbReadDeviceSpace)(HANDLE, ULONG, PVOID, ULONG, ULONG, PULONG);
    NTSTATUS (APIENTRY *DxgkCbSynchronizeExecution)(HANDLE, PKSYNCHRONIZE_ROUTINE, PVOID, ULONG,
        PBOOLEAN);
    void (APIENTRY *DxgkCbNotifyInterrupt)(HANDLE, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *);
    void (APIENTRY *DxgkCbNotifyDpc)(HANDLE);
    NTSTATUS (APIENTRY *DxgkCbQueryVidPnInterface)(D3DKMDT_HVIDPN, DXGK_VIDPN_INTERFACE_VERSION,
        const DXGK_VIDPN_INTERFACE **);
    DXGKCB_LOG_ETW_EVENT DxgkCbLogEtwEvent;
    PVOID (APIENTRY *DxgkCbAcquireHandleData)(const DXGKARGCB_GETHANDLEDATA *,
        PDXGKARG_RELEASE_HANDLE);
    void (APIENTRY *DxgkCbReleaseHandleData)(DXGKARGCB_RELEASEHANDLEDATA);
    NTSTATUS (APIENTRY *DxgkCbAcquirePostDisplayOwnership)(HANDLE, PDXGK_DISPLAY_INFORMATION);
} DXGKRNL_INTERFACE, *PDXGKRNL_INTERFACE;

/* ---- Adapter queries ------------------------------------------------------- */
typedef enum _DXGK_QUERYADAPTERINFOTYPE {
    DXGKQAITYPE_UMDRIVERPRIVATE = 0, DXGKQAITYPE_DRIVERCAPS = 1,
    DXGKQAITYPE_QUERYSEGMENT = 2, DXGKQAITYPE_ALLOCATIONGROUP = 3,
    DXGKQAITYPE_QUERYSEGMENT2 = 4, DXGKQAITYPE_QUERYSEGMENT3 = 5,
    DXGKQAITYPE_NUMPOWERCOMPONENTS = 6, DXGKQAITYPE_POWERCOMPONENTINFO = 7,
    DXGKQAITYPE_PREFERREDGPUNODE = 8, DXGKQAITYPE_POWERCOMPONENTPSTATEINFO = 9,
    DXGKQAITYPE_HISTORYBUFFERPRECISION = 10, DXGKQAITYPE_QUERYSEGMENT4 = 11,
    DXGKQAITYPE_SEGMENTMEMORYSTATE = 12, DXGKQAITYPE_GPUMMUCAPS = 13,
    DXGKQAITYPE_PAGETABLELEVELDESC = 14, DXGKQAITYPE_PHYSICALADAPTERCAPS = 15,
    DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION = 16, DXGKQAITYPE_INTEGRATED_DISPLAY_DESCRIPTOR = 17,
    DXGKQAITYPE_UEFIFRAMEBUFFERRANGES = 18, DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES = 19,
    DXGKQAITYPE_DISPLAYID_DESCRIPTOR = 20, DXGKQAITYPE_FRAMEBUFFERSAVESIZE = 21,
    DXGKQAITYPE_HARDWARERESERVEDRANGES = 22, DXGKQAITYPE_INTEGRATED_DISPLAY_DESCRIPTOR2 = 23,
    DXGKQAITYPE_NODEPERFDATA = 24, DXGKQAITYPE_ADAPTERPERFDATA = 25,
    DXGKQAITYPE_ADAPTERPERFDATA_CAPS = 26, DXGKQAITYPE_GPUVERSION = 27,
    DXGKQAITYPE_DEVICE_TYPE_CAPS = 28, DXGKQAITYPE_WDDMDEVICECAPS = 29,
    DXGKQAITYPE_GPUPCAPS = 30, DXGKQAITYPE_SCANOUT_CAPS = 31,
    DXGKQAITYPE_PARAVIRTUALIZATION_CAPS = 32, DXGKQAITYPE_64BITONLYCAPS = 33,
} DXGK_QUERYADAPTERINFOTYPE;
typedef struct _DXGKARG_QUERYADAPTERINFO {
    DXGK_QUERYADAPTERINFOTYPE Type;
    void *pInputData;
    UINT InputDataSize;
    void *pOutputData;
    UINT OutputDataSize;
    union { struct { UINT VirtualMachineData : 1; UINT Reserved : 31; }; UINT Value; } Flags;
    HANDLE hKmdProcessHandle;
} DXGKARG_QUERYADAPTERINFO;
typedef const DXGKARG_QUERYADAPTERINFO *IN_CONST_PDXGKARG_QUERYADAPTERINFO;

/* The driver asserts this layout (wddm.c): HybridDiscrete at 0x21f and size
 * 0x250 for WDDM 2.9. Fields up to HybridDiscrete are laid out as in the WDK. */
typedef struct _DXGK_DRIVERCAPS {
    PHYSICAL_ADDRESS HighestAcceptableAddress;
    UINT MaxAllocationListSlotId;
    SIZE_T ApertureSegmentCommitLimit;
    UINT MaxPointerWidth, MaxPointerHeight;
    union { struct { UINT Monochrome : 1, Color : 1, MaskedColor : 1, Reserved : 29; }; UINT Value; }
        PointerCaps;
    UINT InterruptMessageNumber, NumberOfSwizzlingRanges, MaxOverlays;
    union { struct { UINT Gamma_Rgb256x3x16:1; } GammaRampCaps; UINT ColorTransformCaps; };
    union {
        struct { UINT NoScreenToScreenBlt : 1, NoOverlapScreenBlt : 1, SupportKernelModeCommandBuffer : 1,
                 NoSameBitmapAlphaBlend : 1, NoSameBitmapStretchBlt : 1, NoSameBitmapTransparentBlt : 1,
                 NoSameBitmapOverlappedAlphaBlend : 1, NoSameBitmapOverlappedStretchBlt : 1,
                 DriverSupportsCddDwmInterop : 1, Reserved0 : 1, AlignmentShift : 4,
                 MaxTextureWidthShift : 3, MaxTextureHeightShift : 3, SupportAllBltRops : 1,
                 SupportMirrorStretchBlt : 1, SupportMonoStretchBltModes : 1,
                 StagingRequiredForDwmInterop : 1, Reserved1 : 1, SupportSoftwareDeviceBitmaps : 1,
                 Reserved : 2; };
        UINT Value;
    } PresentationCaps;
    UINT MaxQueuedFlipOnVSync;
    union {
        struct { UINT FlipOnVSyncWithNoWait : 1, FlipOnVSyncMmIo : 1, FlipInterval : 1,
                 FlipImmediateMmIo : 1, FlipIndependent : 1, FlipImmediateOnHSync : 1,
                 Reserved : 26; };
        UINT Value;
    } FlipCaps;
    union {
        struct { UINT MultiEngineAware : 1, VSyncPowerSaveAware : 1, PreemptionAware : 1,
                 NoDmaPatching : 1, CancelCommandAware : 1, No64BitAtomics : 1,
                 LowIrqlPreemptCommand : 1, HwQueuePacketCap : 5, NativeGpuFence : 1,
                 Reserved : 19; };
        UINT Value;
    } SchedulingCaps;
    struct {
        union {
            struct { UINT OutOfOrderLock : 1, DedicatedPagingEngine : 1, PagingEngineCanSwizzle : 1,
                     SectionBackedPrimary : 1, CrossAdapterResource : 1,
                     VirtualAddressingSupported : 1, GpuMmuSupported : 1, IoMmuSupported : 1,
                     ReplicateGdiContent : 1, NonCpuVisiblePrimary : 1, ParavirtualizationSupported : 1,
                     IoMmuSecureModeSupported : 1, DisableSelfRefreshVRAMInS3 : 1,
                     MapAperture2Supported : 1, Reserved : 18; };
            UINT Value;
        };
        UINT PagingNode;
    } MemoryManagementCaps;
    struct { UINT NbAsymetricProcessingNodes; UINT Reserved[64]; } GpuEngineTopology;
    DXGK_WDDMVERSION WDDMVersion;
    UINT ReservedVirtualAddressCaps[7];
    UINT ReservedDmaBufferCaps[40];
    UINT PreemptionCaps[2];
    BOOLEAN SupportNonVGA, SupportSmoothRotation, SupportPerEngineTDR, SupportDirectFlip,
        SupportMultiPlaneOverlay, SupportRuntimePowerManagement,
        SupportSurpriseRemovalInHibernation, HybridDiscrete;
    UINT MaxOverlayPlanes;
    BOOLEAN HybridIntegrated;
    D3DGPU_VIRTUAL_ADDRESS InternalGpuVirtualAddressRangeStart, InternalGpuVirtualAddressRangeEnd;
    BOOLEAN SupportSurpriseRemoval, SupportMultiPlaneOverlayImmediateFlip,
        CursorScaledWithMultiPlaneOverlayPlane0, HybridAcpiChainingRequired;
    UINT MaxQueuedMultiPlaneOverlayFlipVSync;
    union { UINT Value; } MiscCaps;
    UINT MaxHwQueuedFlips;
    union { UINT Value; } HwQueuedFlipCaps;
} DXGK_DRIVERCAPS;

typedef enum _DXGK_PAGETABLEUPDATEMODE { DXGK_PAGETABLEUPDATE_CPU_VIRTUAL = 0,
    DXGK_PAGETABLEUPDATE_GPU_VIRTUAL = 1, DXGK_PAGETABLEUPDATE_GPU_PHYSICAL = 2 }
    DXGK_PAGETABLEUPDATEMODE;
typedef struct _DXGK_GPUMMUCAPS {
    union {
        struct { UINT ReadOnlyMemorySupported : 1, NoExecuteMemorySupported : 1,
                 CacheCoherentMemorySupported : 1, LargePageSupported : 1, DualPteSupported : 1,
                 AllowNonAlignedLargePageAddress : 1, SysMem64KBPageSupported : 1,
                 ReservedPageTableEntrySupported : 1, Reserved : 24; };
        UINT Value;
    } Flags;
    UINT PageTableUpdateRequireAddressSpaceIdle, ExplicitPageTableInvalidation;
    DXGK_PAGETABLEUPDATEMODE PageTableUpdateMode;
    UINT VirtualAddressBitCount;
    UINT LeafPageTableSizeFor64KPagesInBytes;
    UINT PageTableLevelCount;
    struct { UINT SourcePageTableVaInTransfer : 1; UINT Reserved : 31; } LegacyBehaviors;
} DXGK_GPUMMUCAPS;
typedef struct _DXGK_PAGE_TABLE_LEVEL_DESC {
    UINT PageTableIndexBitCount;
    UINT PageTableSegmentId;
    UINT PagingProcessPageTableSegmentId;
    D3DGPU_SIZE_T PageTableSizeInBytes;
    D3DGPU_SIZE_T PageTableAlignmentInBytes;
} DXGK_PAGE_TABLE_LEVEL_DESC;
typedef struct { UINT LevelIndex, PhysicalAdapterIndex; } DXGK_QUERYPAGETABLELEVELDESCIN;
typedef struct _DXGK_WDDMDEVICECAPS { DXGK_WDDMVERSION WDDMVersion; } DXGK_WDDMDEVICECAPS;
typedef struct _DXGK_WDDMDEVICECAPSIN { ULONG DxgkrnlInterfaceVersion; } DXGK_WDDMDEVICECAPSIN;
typedef struct _DXGK_QUERYPHYSICALADAPTERCAPSIN { UINT PhysicalAdapterIndex; }
    DXGK_QUERYPHYSICALADAPTERCAPSIN;
typedef struct _DXGK_PHYSICALADAPTERCAPS {
    WORD NumExecutionNodes, PagingNodeIndex;
    HANDLE DxgkPhysicalAdapterHandle;
    union {
        struct { UINT IoMmuSupported : 1, GpuMmuSupported : 1, MovePagingSupported : 1,
                 VPRPagingContextRequired : 1, Reserved : 28; };
        UINT Value;
    } Flags;
    UINT VPRPagingNode, VirtualCopyNodeIndex;
} DXGK_PHYSICALADAPTERCAPS;
typedef struct _DXGK_GPUVERSION {
    UINT PhysicalAdapterIndex;
    WCHAR BiosVersion[32];
    WCHAR GpuArchitecture[32];
} DXGK_GPUVERSION;
typedef struct _DXGK_NODE_PERFDATA {
    UINT NodeOrdinal, PhysicalAdapterIndex;
    ULONGLONG Frequency, MaxFrequency, MaxFrequencyOC;
    ULONG Voltage, VoltageMax, VoltageMaxOC;
    ULONGLONG MaxTransitionLatency;
} DXGK_NODE_PERFDATA;
typedef struct _DXGK_ADAPTER_PERFDATA {
    UINT PhysicalAdapterIndex;
    ULONGLONG MemoryFrequency, MaxMemoryFrequency, MaxMemoryFrequencyOC, MemoryBandwidth,
        PCIEBandwidth;
    ULONG FanRPM, Power, Temperature;
    UCHAR PowerStateOverride;
} DXGK_ADAPTER_PERFDATA;
typedef struct _DXGK_ADAPTER_PERFDATACAPS {
    UINT PhysicalAdapterIndex;
    ULONGLONG MaxMemoryBandwidth, MaxPCIEBandwidth;
    ULONG MaxFanRPM, TemperatureMax, TemperatureWarning;
} DXGK_ADAPTER_PERFDATACAPS;
typedef struct _DXGK_DISPLAY_DRIVERCAPS_EXTENSION {
    union {
        struct { UINT SecureDisplaySupport : 1, VirtualModeSupport : 1,
                      HdrFP16ScanoutSupport : 1, HdrARGB10ScanoutSupport : 1,
                      Hdr10MetadataSupport : 1, Reserved : 27; };
        UINT Value;
    };
} DXGK_DISPLAY_DRIVERCAPS_EXTENSION;
typedef struct _DXGK_QAITARGETIN { D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId; } DXGK_QAITARGETIN;
typedef DXGK_QAITARGETIN DXGK_QUERYCOLORIMETRYOVERRIDESIN;
typedef struct _DXGK_COLORIMETRY {
    D3DKMDT_2DREGION RedPoint, GreenPoint, BluePoint, WhitePoint;
    ULONG MinLuminance, MaxLuminance, MaxFullFrameLuminance;
    D3DKMDT_WIRE_FORMAT_AND_PREFERENCE FormatBitDepths;
    union {
        struct { UINT BT2020YCC : 1, BT2020RGB : 1, ST2084 : 1, Reserved : 29; };
        ULONG Value;
    } StandardColorimetryFlags;
} DXGK_COLORIMETRY;
typedef struct _DXGKARG_HISTORYBUFFERPRECISION { UINT PrecisionBits; }
    DXGKARG_HISTORYBUFFERPRECISION;

/* ---- Segments ---------------------------------------------------------- */
typedef struct _DXGK_SEGMENTFLAGS {
    union {
        struct { UINT Aperture : 1, Agp : 1, CpuVisible : 1, UseBanking : 1, CacheCoherent : 1,
                 PitchAlignment : 1, PopulatedFromSystemMemory : 1, PreservedDuringStandby : 1,
                 PreservedDuringHibernate : 1, PartiallyPreservedDuringHibernate : 1,
                 DirectFlip : 1, Use64KBPages : 1, ReservedSysMem : 1, SupportsCpuHostAperture : 1,
                 SupportsCachedCpuHostAperture : 1, ApplicationTarget : 1, VprSupported : 1,
                 VprPreservedDuringStandby : 1, EncryptedPagingSupported : 1, LocalBudgetGroup : 1,
                 NonLocalBudgetGroup : 1, PopulatedByReservedDDRByFirmware : 1, Reserved : 10; };
        UINT Value;
    };
} DXGK_SEGMENTFLAGS;
typedef struct _DXGK_SEGMENTDESCRIPTOR3 {
    DXGK_SEGMENTFLAGS Flags;
    PHYSICAL_ADDRESS BaseAddress;
    SIZE_T Size, CommitLimit, SystemMemoryEndAddress;
    PHYSICAL_ADDRESS CpuTranslatedAddress;
    UINT NumInvalidMemoryRanges;
} DXGK_SEGMENTDESCRIPTOR3;
typedef struct _DXGK_SEGMENTDESCRIPTOR4 {
    DXGK_SEGMENTFLAGS Flags;
    PHYSICAL_ADDRESS BaseAddress;
    SIZE_T Size, CommitLimit, SystemMemoryEndAddress;
    union { PHYSICAL_ADDRESS CpuTranslatedAddress; struct { SIZE_T Size; } CpuHostAperture; };
    UINT NumInvalidMemoryRanges;
    SIZE_T VprRangeStartOffset, VprRangeSize;
    UINT VprAlignment, NumVprSupported, VprReserveSize, NumUEFIFrameBufferRanges;
} DXGK_SEGMENTDESCRIPTOR4;
typedef struct _DXGK_QUERYSEGMENTIN {
    PHYSICAL_ADDRESS AgpApertureBase;
    LARGE_INTEGER AgpApertureSize;
    DXGK_SEGMENTFLAGS AgpFlags;
} DXGK_QUERYSEGMENTIN;
typedef struct _DXGK_QUERYSEGMENTIN4 { UINT PhysicalAdapterIndex; } DXGK_QUERYSEGMENTIN4;
typedef struct _DXGK_QUERYSEGMENTOUT3 {
    UINT NbSegment;
    DXGK_SEGMENTDESCRIPTOR3 *pSegmentDescriptor;
    UINT PagingBufferSegmentId, PagingBufferSize, PagingBufferPrivateDataSize;
} DXGK_QUERYSEGMENTOUT3;
typedef struct _DXGK_QUERYSEGMENTOUT4 {
    UINT NbSegment;
    BYTE *pSegmentDescriptor;
    UINT PagingBufferSegmentId, PagingBufferSize, PagingBufferPrivateDataSize;
    SIZE_T SegmentDescriptorStride;
} DXGK_QUERYSEGMENTOUT4;

/* ---- Devices, contexts, processes ----------------------------------------- */
typedef struct _DXGKARG_CREATEDEVICE {
    HANDLE hDevice;
    union {
        union { struct { UINT SystemDevice : 1, GdiDevice : 1, Reserved : 30; }; UINT Value; } Flags;
        void *pInfo;
    };
    ULONG Pasid;
    HANDLE hKmdProcess;
} DXGKARG_CREATEDEVICE, *INOUT_PDXGKARG_CREATEDEVICE;
typedef struct _DXGK_CONTEXTINFO {
    UINT DmaBufferSize, DmaBufferSegmentSet, DmaBufferPrivateDataSize, AllocationListSize,
        PatchLocationListSize, Reserved;
    union { struct { UINT DriverManagesResidency : 1, Reserved : 31; }; UINT Value; } Caps;
    ULONG PagingCompanionNodeId;
} DXGK_CONTEXTINFO;
typedef struct _DXGKARG_CREATECONTEXT {
    HANDLE hContext;
    UINT NodeOrdinal, EngineAffinity;
    union { struct { UINT SystemContext : 1, GdiContext : 1, VirtualAddressing : 1,
                     SystemProtectedContext : 1, HwQueueSupported : 1, TestContext : 1,
                     Reserved : 26; }; UINT Value; } Flags;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    DXGK_CONTEXTINFO ContextInfo;
} DXGKARG_CREATECONTEXT, *INOUT_PDXGKARG_CREATECONTEXT;
typedef struct _DXGKARG_CREATEPROCESS {
    HANDLE hDxgkProcess, hKmdProcess;
    union { struct { UINT SystemProcess : 1, GdiProcess : 1, VirtualMachineProcess : 1,
                     VirtualMachineWorkerProcess : 1, Reserved : 28; }; UINT Value; } Flags;
    UINT NumPasid;
    ULONG *pPasid;
    HANDLE hKmdVmWorkerProcess;
    UINT ProcessNameLength;
    WCHAR *pProcessName;
} DXGKARG_CREATEPROCESS, *INOUT_PDXGKARG_CREATEPROCESS;
typedef struct _DXGK_PRIMARYCONTEXTDATA {
    HANDLE hContext, hAllocation;
    union { WORD SegmentId; WORD MmuId; };
    union { PHYSICAL_ADDRESS SegmentAddress; D3DGPU_VIRTUAL_ADDRESS VirtualAddress; };
} DXGK_PRIMARYCONTEXTDATA;

/* ---- Allocations -------------------------------------------------------- */
typedef struct _DXGK_ALLOCATIONINFOFLAGS {
    union {
        struct { UINT CpuVisible : 1, PermanentSysMem : 1, Cached : 1, Protected : 1,
                 ExistingSysMem : 1, ExistingKernelSysMem : 1, FromEndOfSegment : 1,
                 Swizzled : 1, Overlay : 1, Capture : 1, UseAlternateVA : 1,
                 SynchronousPaging : 1, LinkMirrored : 1, LinkInstanced : 1, HistoryBuffer : 1,
                 AccessedPhysically : 1, ExplicitResidencyNotification : 1, HardwareProtected : 1,
                 CpuVisibleOnDemand : 1, Reserved : 13; };
        UINT Value;
    };
} DXGK_ALLOCATIONINFOFLAGS;
typedef struct _DXGK_ALLOCATIONINFOFLAGS_WDDM2_0 {
    union {
        struct { UINT CpuVisible : 1, PermanentSysMem : 1, Cached : 1, Protected : 1,
                 ExistingSysMem : 1, ExistingKernelSysMem : 1, FromEndOfSegment : 1,
                 DisableLargePageMapping : 1, Overlay : 1, Capture : 1, CreateInVpr : 1,
                 Reserved00 : 1, Reserved01 : 1, Reserved02 : 1, HistoryBuffer : 1,
                 AccessedPhysically : 1, ExplicitResidencyNotification : 1,
                 HardwareProtected : 1, CpuVisibleOnDemand : 1, Reserved : 13; };
        UINT Value;
    };
} DXGK_ALLOCATIONINFOFLAGS_WDDM2_0;
typedef struct _DXGK_ALLOCATIONUSAGEHINT { UINT Version; UINT v1[8]; } DXGK_ALLOCATIONUSAGEHINT;
typedef struct _DXGK_SEGMENTBANKPREFERENCE { union { UINT Value; }; } DXGK_SEGMENTBANKPREFERENCE;
typedef struct _DXGK_ALLOCATIONINFO {
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    UINT Alignment;
    SIZE_T Size, PitchAlignedSize;
    DXGK_SEGMENTBANKPREFERENCE HintedBank;
    D3DDDI_SEGMENTPREFERENCE PreferredSegment;
    union { UINT SupportedReadSegmentSet; UINT MmuSet; };
    UINT SupportedWriteSegmentSet, EvictionSegmentSet;
    union { UINT MaximumRenamingListLength; UINT PhysicalAdapterIndex; };
    HANDLE hAllocation;
    union { DXGK_ALLOCATIONINFOFLAGS Flags; DXGK_ALLOCATIONINFOFLAGS_WDDM2_0 FlagsWddm2; };
    DXGK_ALLOCATIONUSAGEHINT *pAllocationUsageHint;
    UINT AllocationPriority;
} DXGK_ALLOCATIONINFO;
typedef struct _DXGK_CREATEALLOCATIONFLAGS {
    union { struct { UINT Resource : 1, Reserved : 31; }; UINT Value; };
} DXGK_CREATEALLOCATIONFLAGS;
typedef struct _DXGKARG_CREATEALLOCATION {
    const void *pPrivateDriverData;
    UINT PrivateDriverDataSize, NumAllocations;
    DXGK_ALLOCATIONINFO *pAllocationInfo;
    HANDLE hResource;
    DXGK_CREATEALLOCATIONFLAGS Flags;
} DXGKARG_CREATEALLOCATION, *INOUT_PDXGKARG_CREATEALLOCATION;
typedef struct _DXGKARG_DESTROYALLOCATION {
    UINT NumAllocations;
    const HANDLE *pAllocationList;
    HANDLE hResource;
    union { struct { UINT DestroyResource : 1, Reserved : 31; }; UINT Value; } Flags;
} DXGKARG_DESTROYALLOCATION;
typedef const DXGKARG_DESTROYALLOCATION *IN_CONST_PDXGKARG_DESTROYALLOCATION;
typedef struct _DXGKARG_DESCRIBEALLOCATION {
    HANDLE hAllocation;
    UINT Width, Height;
    D3DDDIFORMAT Format;
    D3DDDI_MULTISAMPLINGMETHOD MultisampleMethod;
    D3DDDI_RATIONAL RefreshRate;
    UINT PrivateDriverFormatAttribute;
    union { struct { UINT Stereo : 1, Reserved : 31; }; UINT Value; } Flags;
    D3DDDI_ROTATION Rotation;
} DXGKARG_DESCRIBEALLOCATION, *INOUT_PDXGKARG_DESCRIBEALLOCATION;
typedef struct _DXGK_OPENALLOCATIONINFO {
    D3DKMT_HANDLE hAllocation;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    HANDLE hDeviceSpecificAllocation;
} DXGK_OPENALLOCATIONINFO;
typedef struct _DXGKARG_OPENALLOCATION {
    UINT NumAllocations;
    DXGK_OPENALLOCATIONINFO *pOpenAllocation;
    void *pPrivateDriverData;
    UINT PrivateDriverSize;
    union { struct { UINT Create : 1, ReadOnly : 1, Reserved : 30; }; UINT Value; } Flags;
    UINT SubresourceIndex;
    SIZE_T SubresourceOffset;
    UINT Pitch;
} DXGKARG_OPENALLOCATION;
typedef const DXGKARG_OPENALLOCATION *IN_CONST_PDXGKARG_OPENALLOCATION;
typedef struct _DXGKARG_CLOSEALLOCATION {
    UINT NumAllocations;
    const HANDLE *pOpenHandleList;
} DXGKARG_CLOSEALLOCATION;
typedef const DXGKARG_CLOSEALLOCATION *IN_CONST_PDXGKARG_CLOSEALLOCATION;
typedef struct _DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA {
    D3DKMDT_STANDARDALLOCATION_TYPE StandardAllocationType;
    union {
        D3DKMDT_SHAREDPRIMARYSURFACEDATA *pCreateSharedPrimarySurfaceData;
        D3DKMDT_SHADOWSURFACEDATA *pCreateShadowSurfaceData;
        D3DKMDT_STAGINGSURFACEDATA *pCreateStagingSurfaceData;
        D3DKMDT_GDISURFACEDATA *pCreateGdiSurfaceData;
    };
    void *pAllocationPrivateDriverData;
    UINT AllocationPrivateDriverDataSize;
    void *pResourcePrivateDriverData;
    UINT ResourcePrivateDriverDataSize;
    UINT PhysicalAdapterIndex;
} DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA, *INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA;

/* ---- Command submission ------------------------------------------------ */
typedef struct _DXGK_ALLOCATIONLIST {
    HANDLE hDeviceSpecificAllocation;
    struct { UINT WriteOperation : 1, SegmentId : 5, Reserved : 26; };
    union { PHYSICAL_ADDRESS PhysicalAddress; D3DGPU_VIRTUAL_ADDRESS VirtualAddress; };
} DXGK_ALLOCATIONLIST;
#define DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT 32u
typedef struct _DXGKARG_RENDER {
    const void *pCommand;
    UINT CommandLength;
    void *pDmaBuffer;
    UINT DmaSize;
    void *pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize;
    DXGK_ALLOCATIONLIST *pAllocationList;
    UINT AllocationListSize;
    D3DDDI_PATCHLOCATIONLIST *pPatchLocationListIn;
    UINT PatchLocationListInSize;
    D3DDDI_PATCHLOCATIONLIST *pPatchLocationListOut;
    UINT PatchLocationListOutSize;
    UINT MultipassOffset, DmaBufferSegmentId;
    PHYSICAL_ADDRESS DmaBufferPhysicalAddress;
} DXGKARG_RENDER, *INOUT_PDXGKARG_RENDER;
typedef struct _DXGK_PRESENTFLAGS {
    union {
        struct { UINT Blt : 1, ColorFill : 1, Flip : 1, FlipWithNoWait : 1, SrcColorKey : 1,
                 DstColorKey : 1, LinearToSrgb : 1, Rotate : 1, FlipStereo : 1,
                 FlipStereoTemporaryMono : 1, FlipStereoPreferRight : 1, BltStereoUseRight : 1,
                 PresentHistoryTokenOnly : 1, PresentHistoryTokenDirtyRects : 1,
                 RedirectedFlip : 1, FlipWithMultiPlaneOverlay : 1, Reserved : 16; };
        UINT Value;
    };
} DXGK_PRESENTFLAGS;
#define DXGK_PRESENT_SOURCE_INDEX 1
#define DXGK_PRESENT_DESTINATION_INDEX 2
#define DXGK_PRESENT_MAX_INDEX DXGK_PRESENT_DESTINATION_INDEX
typedef struct _DXGKARG_PRESENT {
    void *pDmaBuffer;
    UINT DmaSize;
    void *pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize;
    DXGK_ALLOCATIONLIST *pAllocationList;
    D3DDDI_PATCHLOCATIONLIST *pPatchLocationListOut;
    UINT PatchLocationListOutSize, MultipassOffset, Color;
    RECT DstRect, SrcRect;
    UINT SubRectCnt;
    const RECT *pDstSubRects;
    D3DDDI_FLIPINTERVAL_TYPE FlipInterval;
    DXGK_PRESENTFLAGS Flags;
    UINT DmaBufferSegmentId;
    PHYSICAL_ADDRESS DmaBufferPhysicalAddress;
    UINT Reserved;
    D3DGPU_VIRTUAL_ADDRESS DmaBufferGpuVirtualAddress;
    UINT NumSrcAllocations, NumDstAllocations, PrivateDriverDataSize;
    PVOID pPrivateDriverData;
} DXGKARG_PRESENT, *INOUT_PDXGKARG_PRESENT;
typedef struct _DXGK_SUBMITCOMMANDFLAGS {
    union {
        struct { UINT Paging : 1, Present : 1, RedirectedPresent : 1, NullRendering : 1,
                 Flip : 1, FlipWithNoWait : 1, ContextSwitch : 1, Resubmission : 1,
                 VirtualMachineData : 1, Reserved : 23; };
        UINT Value;
    };
} DXGK_SUBMITCOMMANDFLAGS;
typedef struct _DXGKARG_PATCH {
    union { HANDLE hDevice; HANDLE hContext; };
    UINT DmaBufferSegmentId;
    PHYSICAL_ADDRESS DmaBufferPhysicalAddress;
    void *pDmaBuffer;
    UINT DmaBufferSize, DmaBufferSubmissionStartOffset, DmaBufferSubmissionEndOffset;
    void *pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize, DmaBufferPrivateDataSubmissionStartOffset,
        DmaBufferPrivateDataSubmissionEndOffset;
    const DXGK_ALLOCATIONLIST *pAllocationList;
    UINT AllocationListSize;
    const D3DDDI_PATCHLOCATIONLIST *pPatchLocationList;
    UINT PatchLocationListSize, PatchLocationListSubmissionStart,
        PatchLocationListSubmissionLength, SubmissionFenceId;
    DXGK_SUBMITCOMMANDFLAGS Flags;
    UINT EngineOrdinal;
} DXGKARG_PATCH;
typedef const DXGKARG_PATCH *IN_CONST_PDXGKARG_PATCH;
typedef struct _DXGKARG_SUBMITCOMMAND {
    union { HANDLE hDevice; HANDLE hContext; };
    UINT DmaBufferSegmentId;
    PHYSICAL_ADDRESS DmaBufferPhysicalAddress;
    UINT DmaBufferSize, DmaBufferSubmissionStartOffset, DmaBufferSubmissionEndOffset;
    void *pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize, DmaBufferPrivateDataSubmissionStartOffset,
        DmaBufferPrivateDataSubmissionEndOffset, SubmissionFenceId;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    D3DDDI_FLIPINTERVAL_TYPE FlipInterval;
    DXGK_SUBMITCOMMANDFLAGS Flags;
    UINT EngineOrdinal;
    D3DGPU_VIRTUAL_ADDRESS DmaBufferVirtualAddress;
    UINT NodeOrdinal;
} DXGKARG_SUBMITCOMMAND;
typedef const DXGKARG_SUBMITCOMMAND *IN_CONST_PDXGKARG_SUBMITCOMMAND;
typedef struct _DXGKARG_SUBMITCOMMANDVIRTUAL {
    HANDLE hContext;
    D3DGPU_VIRTUAL_ADDRESS DmaBufferVirtualAddress;
    UINT DmaBufferSize;
    void *pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize, DmaBufferUmdPrivateDataSize, SubmissionFenceId;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    D3DDDI_FLIPINTERVAL_TYPE FlipInterval;
    DXGK_SUBMITCOMMANDFLAGS Flags;
    UINT EngineOrdinal, NodeOrdinal;
} DXGKARG_SUBMITCOMMANDVIRTUAL;
typedef const DXGKARG_SUBMITCOMMANDVIRTUAL *IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL;
typedef struct _DXGKARG_PREEMPTCOMMAND {
    UINT PreemptionFenceId, NodeOrdinal, EngineOrdinal;
    union { struct { UINT Reserved : 32; }; UINT Value; } Flags;
} DXGKARG_PREEMPTCOMMAND;
typedef const DXGKARG_PREEMPTCOMMAND *IN_CONST_PDXGKARG_PREEMPTCOMMAND;
typedef struct _DXGKARG_CANCELCOMMAND {
    HANDLE hContext;
    void *pDmaBuffer;
    UINT DmaBufferSize, DmaBufferSubmissionStartOffset, DmaBufferSubmissionEndOffset;
    void *pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize, DmaBufferPrivateDataSubmissionStartOffset,
        DmaBufferPrivateDataSubmissionEndOffset;
    const DXGK_ALLOCATIONLIST *pAllocationList;
    UINT AllocationListSize;
    const D3DDDI_PATCHLOCATIONLIST *pPatchLocationList;
    UINT PatchLocationListSize, PatchLocationListSubmissionStart,
        PatchLocationListSubmissionLength, SubmissionFenceId;
    DXGK_SUBMITCOMMANDFLAGS Flags;
    UINT EngineOrdinal;
} DXGKARG_CANCELCOMMAND;
typedef const DXGKARG_CANCELCOMMAND *IN_CONST_PDXGKARG_CANCELCOMMAND;
typedef struct _DXGKARG_QUERYCURRENTFENCE { UINT NodeOrdinal, EngineOrdinal, CurrentFence; }
    DXGKARG_QUERYCURRENTFENCE, *INOUT_PDXGKARG_QUERYCURRENTFENCE;
typedef struct _DXGK_ENGINESTATUS {
    union { struct { UINT Responsive : 1, Reserved : 31; }; UINT Value; };
} DXGK_ENGINESTATUS;
typedef struct _DXGKARG_QUERYENGINESTATUS { UINT NodeOrdinal, EngineOrdinal;
    DXGK_ENGINESTATUS EngineStatus; } DXGKARG_QUERYENGINESTATUS, *INOUT_PDXGKARG_QUERYENGINESTATUS;
typedef struct _DXGKARG_RESETENGINE { UINT NodeOrdinal, EngineOrdinal, LastAbortedFenceId; }
    DXGKARG_RESETENGINE, *INOUT_PDXGKARG_RESETENGINE;
typedef struct _DXGKARG_QUERYDEPENDENTENGINEGROUP { UINT NodeOrdinal, EngineOrdinal;
    ULONGLONG DependentNodeOrdinalMask; } DXGKARG_QUERYDEPENDENTENGINEGROUP,
    *INOUT_DXGKARG_QUERYDEPENDENTENGINEGROUP;
typedef enum _DXGK_ENGINE_TYPE { DXGK_ENGINE_TYPE_OTHER = 0, DXGK_ENGINE_TYPE_3D = 1 }
    DXGK_ENGINE_TYPE;
typedef struct _DXGK_NODEMETADATA_FLAGS { union { UINT Value; }; } DXGK_NODEMETADATA_FLAGS;
typedef struct _DXGKARG_GETNODEMETADATA {
    DXGK_ENGINE_TYPE EngineType;
    WCHAR FriendlyName[32];
    DXGK_NODEMETADATA_FLAGS Flags;
    BOOLEAN GpuMmuSupported, IoMmuSupported;
} DXGKARG_GETNODEMETADATA, *OUT_PDXGKARG_GETNODEMETADATA;
#define DXGKNODEMETADATA_GETNODEORDINAL(id) ((id) & 0xffffu)
#define DXGKNODEMETADATA_GETPHYSICALADAPTERINDEX(id) (((id) >> 16) & 0xffffu)
typedef struct _DXGKARG_CALIBRATEGPUCLOCK { ULONGLONG GpuFrequency, GpuClockCounter,
    CpuClockCounter; } DXGKARG_CALIBRATEGPUCLOCK, *OUT_PDXGKARG_CALIBRATEGPUCLOCK;
typedef struct _DXGKARG_COLLECTDBGINFO {
    UINT Reason;
    void *pBuffer;
    SIZE_T BufferSize;
    void *pExtension;
} DXGKARG_COLLECTDBGINFO;
typedef const DXGKARG_COLLECTDBGINFO *IN_CONST_PDXGKARG_COLLECTDBGINFO;
typedef struct _DXGKARG_ESCAPE {
    HANDLE hDevice;
    union { struct { UINT HardwareAccess : 1, DeviceStatusQuery : 1, ChangeFrameLatency : 1,
                     NoAdapterSynchronization : 1, Reserved : 1, VirtualMachineData : 1,
                     DriverKnownEscape : 1, DriverCommonEscape : 1, Reserved2 : 24; };
            UINT Value; } Flags;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    HANDLE hContext;
    HANDLE hKmdProcessHandle;
} DXGKARG_ESCAPE;
typedef const DXGKARG_ESCAPE *IN_CONST_PDXGKARG_ESCAPE;

/* ---- Paging buffers and GPU-MMU ------------------------------------------ */
typedef enum _DXGK_BUILDPAGINGBUFFER_OPERATION {
    DXGK_OPERATION_TRANSFER = 0, DXGK_OPERATION_FILL = 1, DXGK_OPERATION_DISCARD_CONTENT = 2,
    DXGK_OPERATION_READ_PHYSICAL = 3, DXGK_OPERATION_WRITE_PHYSICAL = 4,
    DXGK_OPERATION_MAP_APERTURE_SEGMENT = 5, DXGK_OPERATION_UNMAP_APERTURE_SEGMENT = 6,
    DXGK_OPERATION_SPECIAL_LOCK_TRANSFER = 7, DXGK_OPERATION_VIRTUAL_TRANSFER = 8,
    DXGK_OPERATION_VIRTUAL_FILL = 9, DXGK_OPERATION_INIT_CONTEXT_RESOURCE = 10,
    DXGK_OPERATION_UPDATE_PAGE_TABLE = 11, DXGK_OPERATION_FLUSH_TLB = 12,
    DXGK_OPERATION_COPY_PAGE_TABLE_ENTRIES = 13, DXGK_OPERATION_UPDATE_CONTEXT_ALLOCATION = 14,
    DXGK_OPERATION_NOTIFY_RESIDENCY = 15, DXGK_OPERATION_SIGNAL_MONITORED_FENCE = 16,
} DXGK_BUILDPAGINGBUFFER_OPERATION;
typedef struct _DXGK_PTE {
    union {
        struct { ULONGLONG Valid : 1, Zero : 1, CacheCoherent : 1, ReadOnly : 1, NoExecute : 1,
                 Segment : 5, LargePage : 1, PhysicalAdapterIndex : 6, PageTablePageSize : 2,
                 SystemReserved0 : 1, Reserved : 44; };
        ULONGLONG Flags;
    };
    union { ULONGLONG PageAddress; ULONGLONG PageTableAddress; };
} DXGK_PTE;
typedef struct _DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE {
    UINT PageTableSegmentId;
    union { D3DGPU_VIRTUAL_ADDRESS GpuVirtual; PVOID CpuVirtual; } PageTableAddress;
    DXGK_PAGETABLEUPDATEMODE UpdateMode;
    HANDLE hProcess;
    PVOID PageTableCpuAddress;
    UINT StartIndex, NumPageTableEntries;
    DXGK_PTE *pPageTableEntries;
    D3DGPU_VIRTUAL_ADDRESS FirstPteVirtualAddress;
    UINT PageTableLevel;
    union { struct { UINT Repeat : 1, NotifyEviction : 1, NotifyResidency : 1, Use64KBPages : 1, Reserved : 28; };
            UINT Value; } Flags;
    ULONGLONG DriverProtection;
    D3DGPU_VIRTUAL_ADDRESS AllocationVirtualAddress;
    HANDLE hPagingProcess;
} DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE;
typedef struct _DXGK_BUILDPAGINGBUFFER_FLUSHTLB {
    PHYSICAL_ADDRESS RootPageTableAddress;
    HANDLE hProcess;
    D3DGPU_VIRTUAL_ADDRESS StartVirtualAddress, EndVirtualAddress;
} DXGK_BUILDPAGINGBUFFER_FLUSHTLB;
typedef struct _DXGKARG_BUILDPAGINGBUFFER {
    void *pDmaBuffer;
    UINT DmaSize;
    void *pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize;
    DXGK_BUILDPAGINGBUFFER_OPERATION Operation;
    UINT MultipassOffset;
    union {
        struct { HANDLE hDevice, hAllocation; UINT SegmentId; SIZE_T OffsetInPages;
                 SIZE_T NumberOfPages; PMDL pMdl; PVOID DriverAllocationHandle;
                 union { struct { UINT CacheCoherent : 1, SnoopedAccess : 1, Reserved : 30; };
                         UINT Value; } Flags;
                 ULONG MdlOffset; } MapApertureSegment;
        struct { HANDLE hDevice, hAllocation; UINT SegmentId; SIZE_T OffsetInPages;
                 SIZE_T NumberOfPages; PHYSICAL_ADDRESS DummyPage; PVOID DriverAllocationHandle; }
            UnmapApertureSegment;
        DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE UpdatePageTable;
        DXGK_BUILDPAGINGBUFFER_FLUSHTLB FlushTlb;
        struct { UINT Reserved[64]; } Reserved;
    };
    HANDLE hSystemContext;
    D3DGPU_VIRTUAL_ADDRESS DmaBufferGpuVirtualAddress;
    UINT DmaBufferWriteOffset;
} DXGKARG_BUILDPAGINGBUFFER, *IN_PDXGKARG_BUILDPAGINGBUFFER;
typedef struct _DXGKARG_GETROOTPAGETABLESIZE {
    UINT NumberOfPte;
    UINT PageDirectoryOffset;
} DXGKARG_GETROOTPAGETABLESIZE, *INOUT_PDXGKARG_GETROOTPAGETABLESIZE;
typedef struct _D3DGPU_PHYSICAL_ADDRESS { UINT SegmentId, Padding; UINT64 SegmentOffset; }
    D3DGPU_PHYSICAL_ADDRESS;
typedef struct _DXGKARG_SETROOTPAGETABLE {
    HANDLE hContext;
    D3DGPU_PHYSICAL_ADDRESS Address;
    UINT NumEntries;
} DXGKARG_SETROOTPAGETABLE;
typedef const DXGKARG_SETROOTPAGETABLE *IN_CONST_PDXGKARG_SETROOTPAGETABLE;

/* ---- Display ------------------------------------------------------------ */
typedef struct _DXGKARG_SETVIDPNSOURCEADDRESS {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    UINT PrimarySegment;
    PHYSICAL_ADDRESS PrimaryAddress;
    HANDLE hAllocation;
    UINT ContextCount;
    HANDLE Context[65];
    union { struct { UINT ModeChange : 1, FlipImmediate : 1, FlipOnNextVSync : 1,
                     FlipStereo : 1, FlipStereoTemporaryMono : 1, FlipStereoPreferRight : 1,
                     SharedPrimaryTransition : 1, IndependentFlipExclusive : 1, MoveFlip : 1,
                     Reserved : 23; }; UINT Value; } Flags;
    UINT Duration;
} DXGKARG_SETVIDPNSOURCEADDRESS;
typedef const DXGKARG_SETVIDPNSOURCEADDRESS *IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS;
typedef struct _DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 {
    union { UINT Value; } Flags;
    RECT SrcRect, DstRect, ClipRect;
    D3DDDI_ROTATION Rotation;
    union { UINT Value; } Blend;
    UINT ColorSpaceType, StretchQuality, SDRWhiteLevel, DirtyRectCnt;
    const RECT *pDirtyRects;
} DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3;
typedef struct _DXGK_MULTIPLANE_OVERLAY_PLANE3 {
    UINT LayerIndex;
    ULONGLONG PresentId;
    union { struct { UINT Enabled : 1, FlipImmediate : 1, FlipImmediateNoTearing : 1,
                     SharedPrimaryTransition : 1, IndependentFlipExclusive : 1,
                     FlipOnNextVSync : 1, Reserved : 26; }; UINT Value; } InputFlags;
    union { struct { UINT FlipConvertedToImmediate : 1, PostPresentNeeded : 1, HsyncInterruptCompletion : 1,
                     Reserved : 29; }; UINT Value; } OutputFlags;
    UINT MaxImmediateFlipLine;
    UINT ContextCount;
    DXGK_PRIMARYCONTEXTDATA **ppContextData;
    UINT DriverPrivateDataSize;
    PVOID pDriverPrivateData;
    DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 PlaneAttributes;
} DXGK_MULTIPLANE_OVERLAY_PLANE3;
typedef enum {
    D3DDDI_HDR_METADATA_TYPE_NONE,
    D3DDDI_HDR_METADATA_TYPE_HDR10,
    D3DDDI_HDR_METADATA_TYPE_HDR10PLUS,
} D3DDDI_HDR_METADATA_TYPE;
typedef struct {
    USHORT RedPrimary[2], GreenPrimary[2], BluePrimary[2], WhitePoint[2];
    ULONG MaxMasteringLuminance, MinMasteringLuminance;
    USHORT MaxContentLightLevel, MaxFrameAverageLightLevel;
} D3DDDI_HDR_METADATA_HDR10;
typedef struct {
    D3DDDI_HDR_METADATA_TYPE Type;
    UINT Size;
    PVOID pMetaData;
} DXGK_HDR_METADATA;
typedef struct _DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    union { struct { UINT FlipStereo : 1, FlipStereoTemporaryMono : 1, FlipStereoPreferRight : 1,
                     RetryAtLowerIrql : 1, Reserved : 28; }; UINT Value; } InputFlags;
    union { struct { UINT PrePresentNeeded : 1, HwFlipQueueDrainNeeded : 1,
                     HwFlipQueueDrainAllPlanes : 1, HwFlipQueueDrainAllSources : 1,
                     Reserved : 28; }; UINT Value; } OutputFlags;
    UINT PlaneCount;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 **ppPlanes;
    PVOID pPostComposition;
    UINT Duration;
    DXGK_HDR_METADATA *pHDRMetaData;
    UINT64 TargetFlipTime;
} DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3,
    *IN_OUT_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3;
typedef struct _DXGKARG_SETVIDPNSOURCEVISIBILITY {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    BOOLEAN Visible;
} DXGKARG_SETVIDPNSOURCEVISIBILITY;
typedef const DXGKARG_SETVIDPNSOURCEVISIBILITY *IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY;
typedef void (APIENTRY *DXGKCB_PRESENT_DISPLAYONLY_PROGRESS)(HANDLE,
    const DXGKARGCB_PRESENT_DISPLAYONLY_PROGRESS *);
typedef struct _D3DKMT_MOVE_RECT { POINT SourcePoint; RECT DestRect; } D3DKMT_MOVE_RECT;
typedef struct _DXGKARG_PRESENT_DISPLAYONLY {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    void *pSource;
    ULONG BytesPerPixel;
    LONG Pitch;
    union { struct { UINT Rotate : 1, Reserved : 31; }; UINT Value; } Flags;
    ULONG NumMoves;
    D3DKMT_MOVE_RECT *pMoves;
    ULONG NumDirtyRects;
    RECT *pDirtyRect;
    DXGKCB_PRESENT_DISPLAYONLY_PROGRESS pfnPresentDisplayOnlyProgress;
} DXGKARG_PRESENT_DISPLAYONLY;
typedef const DXGKARG_PRESENT_DISPLAYONLY *IN_CONST_PDXGKARG_PRESENT_DISPLAYONLY;
typedef struct _DXGKARG_QUERYVIDPNHWCAPABILITY {
    D3DKMDT_HVIDPN hFunctionalVidPn;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    D3DKMDT_VIDPN_HW_CAPABILITY VidPnHWCaps;
} DXGKARG_QUERYVIDPNHWCAPABILITY, *INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY;
typedef struct _DXGKARG_GETSCANLINE {
    D3DDDI_VIDEO_PRESENT_TARGET_ID VidPnTargetId;
    BOOLEAN InVerticalBlank;
    UINT ScanLine;
} DXGKARG_GETSCANLINE, *INOUT_PDXGKARG_GETSCANLINE;
typedef struct _DXGKARG_SETPOINTERPOSITION {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    INT X, Y;
    union { struct { UINT Visible : 1, Reserved : 31; }; UINT Value; } Flags;
} DXGKARG_SETPOINTERPOSITION;
typedef const DXGKARG_SETPOINTERPOSITION *IN_CONST_PDXGKARG_SETPOINTERPOSITION;
typedef struct _DXGKARG_SETPOINTERSHAPE {
    union { struct { UINT Monochrome : 1, Color : 1, MaskedColor : 1, Reserved : 29; }; UINT Value; }
        Flags;
    UINT Width, Height, Pitch;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    const void *pPixels;
    UINT XHot, YHot;
} DXGKARG_SETPOINTERSHAPE;
typedef const DXGKARG_SETPOINTERSHAPE *IN_CONST_PDXGKARG_SETPOINTERSHAPE;
typedef struct _DXGKARG_SETPALETTE {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    UINT FirstEntry, NumEntries;
    D3DKMDT_PALETTEDATA *pLookupTable;
} DXGKARG_SETPALETTE;
typedef const DXGKARG_SETPALETTE *IN_CONST_PDXGKARG_SETPALETTE;
typedef struct _DXGKARG_SETSTABLEPOWERSTATE { BOOLEAN Enabled; } DXGKARG_SETSTABLEPOWERSTATE;
typedef const DXGKARG_SETSTABLEPOWERSTATE *IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE;
typedef struct _DXGK_MONITORLINKINFO {
    union { UINT Value; } UsageHints;
    union { UINT Value; } Capabilities;
    D3DKMDT_WIRE_FORMAT_AND_PREFERENCE DitheringSupport;
} DXGK_MONITORLINKINFO;
typedef struct _DXGKARG_UPDATEMONITORLINKINFO {
    D3DDDI_VIDEO_PRESENT_TARGET_ID VideoPresentTargetId;
    DXGK_MONITORLINKINFO MonitorLinkInfo;
} DXGKARG_UPDATEMONITORLINKINFO, *INOUT_PDXGKARG_UPDATEMONITORLINKINFO;
typedef struct _DXGKARG_COMMITVIDPN {
    D3DKMDT_HVIDPN hFunctionalVidPn;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID AffectedVidPnSourceId;
    D3DKMDT_MONITOR_CONNECTIVITY_CHECKS MonitorConnectivityChecks;
    HANDLE hPrimaryAllocation;
    struct { UINT PathPowerTransition : 1, PathPoweredOff : 1, Reserved : 30; } Flags;
} DXGKARG_COMMITVIDPN;
typedef const DXGKARG_COMMITVIDPN *const IN_CONST_PDXGKARG_COMMITVIDPN_CONST;
typedef struct _DXGK_ENUM_PIVOT {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    D3DDDI_VIDEO_PRESENT_TARGET_ID VidPnTargetId;
} DXGK_ENUM_PIVOT;
typedef struct _DXGKARG_ENUMVIDPNCOFUNCMODALITY {
    D3DKMDT_HVIDPN hConstrainingVidPn;
    D3DKMDT_ENUMCOFUNCMODALITY_PIVOT_TYPE EnumPivotType;
    DXGK_ENUM_PIVOT EnumPivot;
} DXGKARG_ENUMVIDPNCOFUNCMODALITY;
typedef const DXGKARG_ENUMVIDPNCOFUNCMODALITY *const IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST;
typedef struct _DXGKARG_ISSUPPORTEDVIDPN {
    D3DKMDT_HVIDPN hDesiredVidPn;
    BOOLEAN IsVidPnSupported;
} DXGKARG_ISSUPPORTEDVIDPN, *INOUT_PDXGKARG_ISSUPPORTEDVIDPN;
typedef enum _DXGK_RECOMMENDFUNCTIONALVIDPN_REASON { RFVR_UNINITIALIZED = 0, RFVR_HOTKEY = 1,
    RFVR_USERMODE = 2 } DXGK_RECOMMENDFUNCTIONALVIDPN_REASON;
typedef struct _DXGKARG_RECOMMENDFUNCTIONALVIDPN {
    UINT NumberOfVidPnTargets;
    const D3DDDI_VIDEO_PRESENT_TARGET_ID *pVidPnTargetPrioritizationVector;
    D3DKMDT_HVIDPN hRecommendedFunctionalVidPn;
    DXGK_RECOMMENDFUNCTIONALVIDPN_REASON RequestReason;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
} DXGKARG_RECOMMENDFUNCTIONALVIDPN;
typedef const DXGKARG_RECOMMENDFUNCTIONALVIDPN *const IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST;
typedef struct _DXGKARG_RECOMMENDMONITORMODES {
    D3DDDI_VIDEO_PRESENT_TARGET_ID VideoPresentTargetId;
    D3DKMDT_HMONITORSOURCEMODESET hMonitorSourceModeSet;
    const DXGK_MONITORSOURCEMODESET_INTERFACE *pMonitorSourceModeSetInterface;
} DXGKARG_RECOMMENDMONITORMODES;
typedef const DXGKARG_RECOMMENDMONITORMODES *const IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST;
typedef struct _DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH {
    D3DKMDT_VIDPN_PRESENT_PATH VidPnPresentPathInfo;
} DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH;
typedef const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *const
    IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST;

/* ---- Driver registration ------------------------------------------------- */
/* Every DDI slot is an untyped pointer: the fake records the table, and host
 * tests call the miniport's functions directly (they include wddm.c). */
typedef struct _DRIVER_INITIALIZATION_DATA {
    ULONG Version;
    PVOID DxgkDdiAddDevice, DxgkDdiStartDevice, DxgkDdiStopDevice, DxgkDdiRemoveDevice,
        DxgkDdiDispatchIoRequest, DxgkDdiInterruptRoutine, DxgkDdiDpcRoutine,
        DxgkDdiQueryChildRelations, DxgkDdiQueryChildStatus, DxgkDdiQueryDeviceDescriptor,
        DxgkDdiSetPowerState, DxgkDdiNotifyAcpiEvent, DxgkDdiResetDevice, DxgkDdiUnload,
        DxgkDdiQueryInterface, DxgkDdiControlEtwLogging, DxgkDdiQueryAdapterInfo,
        DxgkDdiCreateDevice, DxgkDdiCreateAllocation, DxgkDdiDestroyAllocation,
        DxgkDdiDescribeAllocation, DxgkDdiGetStandardAllocationDriverData, DxgkDdiPatch,
        DxgkDdiSubmitCommand, DxgkDdiPreemptCommand, DxgkDdiBuildPagingBuffer, DxgkDdiSetPalette,
        DxgkDdiSetPointerPosition, DxgkDdiSetPointerShape, DxgkDdiResetFromTimeout,
        DxgkDdiRestartFromTimeout, DxgkDdiEscape, DxgkDdiCollectDbgInfo,
        DxgkDdiQueryCurrentFence, DxgkDdiIsSupportedVidPn, DxgkDdiRecommendFunctionalVidPn,
        DxgkDdiEnumVidPnCofuncModality, DxgkDdiSetVidPnSourceAddress,
        DxgkDdiSetVidPnSourceVisibility, DxgkDdiCommitVidPn, DxgkDdiUpdateActiveVidPnPresentPath,
        DxgkDdiRecommendMonitorModes, DxgkDdiGetScanLine, DxgkDdiControlInterrupt,
        DxgkDdiDestroyDevice, DxgkDdiOpenAllocation, DxgkDdiCloseAllocation, DxgkDdiRender,
        DxgkDdiPresent, DxgkDdiCreateContext, DxgkDdiDestroyContext,
        DxgkDdiQueryVidPnHWCapability, DxgkDdiSetPowerComponentFState,
        DxgkDdiQueryDependentEngineGroup, DxgkDdiQueryEngineStatus, DxgkDdiResetEngine,
        DxgkDdiStopDeviceAndReleasePostDisplayOwnership, DxgkDdiSystemDisplayEnable,
        DxgkDdiSystemDisplayWrite, DxgkDdiCancelCommand, DxgkDdiPowerRuntimeControlRequest,
        DxgkDdiGetNodeMetadata, DxgkDdiCalibrateGpuClock, DxgkDdiSubmitCommandVirtual,
        DxgkDdiSetRootPageTable, DxgkDdiGetRootPageTableSize, DxgkDdiCreateProcess,
        DxgkDdiDestroyProcess, DxgkDdiSetStablePowerState,
        DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3, DxgkDdiUpdateMonitorLinkInfo,
        DxgkDdiSetTargetAdjustedColorimetry,
        DxgkDdiDsiCaps, DxgkDdiDsiTransmission, DxgkDdiDsiReset, DxgkDdiPresentDisplayOnly;
} DRIVER_INITIALIZATION_DATA;
NTSTATUS DxgkInitialize(PDRIVER_OBJECT driver, PUNICODE_STRING registry_path,
                        DRIVER_INITIALIZATION_DATA *data);

#endif
