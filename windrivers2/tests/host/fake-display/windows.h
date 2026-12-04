/* SPDX-License-Identifier: MIT */
/* Host declarations for the DisplayConfig fields used by the collector. */
#ifndef OSVGPU_FAKE_DISPLAY_WINDOWS_H
#define OSVGPU_FAKE_DISPLAY_WINDOWS_H

#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t UINT32;
typedef long LONG;
/* The collector prints the unsigned bit pattern using Windows' %lx. */
typedef struct { unsigned long LowPart, HighPart; } LUID;
typedef struct { UINT32 Numerator, Denominator; } DISPLAYCONFIG_RATIONAL;
typedef struct { UINT32 cx, cy; } DISPLAYCONFIG_2DREGION;
typedef struct {
    uint64_t pixelRate;
    DISPLAYCONFIG_RATIONAL hSyncFreq, vSyncFreq;
    DISPLAYCONFIG_2DREGION activeSize, totalSize;
    UINT32 videoStandard, scanLineOrdering;
} DISPLAYCONFIG_VIDEO_SIGNAL_INFO;
typedef struct {
    UINT32 width, height, pixelFormat;
    struct { LONG x, y; } position;
} DISPLAYCONFIG_SOURCE_MODE;
typedef struct { DISPLAYCONFIG_VIDEO_SIGNAL_INFO targetVideoSignalInfo; } DISPLAYCONFIG_TARGET_MODE;
typedef struct {
    LUID adapterId;
    UINT32 id, infoType;
    DISPLAYCONFIG_SOURCE_MODE sourceMode;
    DISPLAYCONFIG_TARGET_MODE targetMode;
} DISPLAYCONFIG_MODE_INFO;
typedef struct { LUID adapterId; UINT32 id, modeInfoIdx, statusFlags; } DISPLAYCONFIG_PATH_SOURCE_INFO;
typedef struct {
    LUID adapterId;
    UINT32 id, modeInfoIdx, statusFlags, outputTechnology, rotation, scaling, scanLineOrdering;
    int targetAvailable;
    DISPLAYCONFIG_RATIONAL refreshRate;
} DISPLAYCONFIG_PATH_TARGET_INFO;
typedef struct {
    DISPLAYCONFIG_PATH_SOURCE_INFO sourceInfo;
    DISPLAYCONFIG_PATH_TARGET_INFO targetInfo;
    UINT32 flags;
} DISPLAYCONFIG_PATH_INFO;

typedef UINT32 DISPLAYCONFIG_TOPOLOGY_ID;
typedef enum {
    DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME = 1,
    DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME = 2,
    DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME = 4,
} DISPLAYCONFIG_DEVICE_INFO_TYPE;
typedef struct {
    DISPLAYCONFIG_DEVICE_INFO_TYPE type;
    UINT32 size;
    LUID adapterId;
    UINT32 id;
} DISPLAYCONFIG_DEVICE_INFO_HEADER;
typedef struct {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    wchar_t viewGdiDeviceName[32];
} DISPLAYCONFIG_SOURCE_DEVICE_NAME;
typedef struct {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    wchar_t monitorDevicePath[128], monitorFriendlyDeviceName[64];
} DISPLAYCONFIG_TARGET_DEVICE_NAME;
typedef struct {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    wchar_t adapterDevicePath[128];
} DISPLAYCONFIG_ADAPTER_NAME;

enum {
    QDC_ONLY_ACTIVE_PATHS = 2,
    DISPLAYCONFIG_PATH_ACTIVE = 1,
    DISPLAYCONFIG_SOURCE_IN_USE = 1,
    DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE = 1,
    DISPLAYCONFIG_MODE_INFO_TYPE_TARGET = 2,
    DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI = 5,
    ERROR_SUCCESS = 0,
    ERROR_ACCESS_DENIED = 5,
    ERROR_GEN_FAILURE = 31,
    ERROR_INSUFFICIENT_BUFFER = 122,
    ERROR_NOT_FOUND = 1168,
};

LONG GetDisplayConfigBufferSizes(UINT32 flags, UINT32 *paths, UINT32 *modes);
LONG QueryDisplayConfig(UINT32 flags, UINT32 *paths, DISPLAYCONFIG_PATH_INFO *path,
                        UINT32 *modes, DISPLAYCONFIG_MODE_INFO *mode,
                        DISPLAYCONFIG_TOPOLOGY_ID *topology);
LONG DisplayConfigGetDeviceInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER *header);
int display_fixture_printf(const wchar_t *format, ...);
int display_fixture_run(void);

#ifdef __cplusplus
}
#endif

#endif
