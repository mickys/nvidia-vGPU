/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_INTERNAL_MODE_LIST
#define OSVGPU_INTERNAL_MODE_LIST 0
#endif

/* Each size has one 60 Hz source format; target timings additionally
 * identify the refresh rate. Keep 60 Hz first for POST/EDID preference. */
typedef struct osvgpu_wddm_display_mode {
    ULONG width, height, total_width, total_height, hz;
} osvgpu_wddm_display_mode;

/* Streaming timings use integral 10 kHz EDID clocks at every rate. */
#if OSVGPU_INTERNAL_MODE_LIST
#define OSVGPU_900_TOTAL 1800, 950
#define OSVGPU_1440_TOTAL 2800, 1500
#endif

static const osvgpu_wddm_display_mode osvgpu_wddm_display_modes[] = {
    {800, 600, 1056, 628, 60},
    {1024, 768, 1344, 806, 60},
    {1280, 800, 1440, 823, 60},
    {1920, 1080, 2200, 1125, 60},
#if OSVGPU_INTERNAL_MODE_LIST
    {1280, 720, 1650, 750, 60},
    {2560, 1440, OSVGPU_1440_TOTAL, 60},
    {3840, 2160, 4400, 2250, 60},
    {1600, 900, OSVGPU_900_TOTAL, 60},
    {1920, 1200, 2080, 1235, 60},
    {2560, 1600, 2720, 1646, 60},
    {1920, 1080, 2200, 1125, 30},
    {1920, 1080, 2200, 1125, 120},
    {1280, 720, 3300, 750, 30},

    {1280, 720, 1650, 750, 120},
    {2560, 1440, OSVGPU_1440_TOTAL, 30},
    {2560, 1440, OSVGPU_1440_TOTAL, 120},
    {3840, 2160, 4400, 2250, 30},
    {1600, 900, OSVGPU_900_TOTAL, 30},
    {1600, 900, OSVGPU_900_TOTAL, 120},
#endif
};

static const osvgpu_wddm_display_mode *osvgpu_wddm_find_display_mode(
    ULONG width, ULONG height)
{
    ULONG i;
    for (i = 0; i < ARRAYSIZE(osvgpu_wddm_display_modes); ++i) {
        if (osvgpu_wddm_display_modes[i].width == width &&
            osvgpu_wddm_display_modes[i].height == height)
            return &osvgpu_wddm_display_modes[i];
    }
    return NULL;
}

static ULONGLONG osvgpu_wddm_pixel_rate(const osvgpu_wddm_display_mode *mode)
{
    return (ULONGLONG)mode->total_width * mode->total_height * mode->hz;
}

/* The caller has zeroed the structure that holds the signal. */
static VOID osvgpu_wddm_fill_signal(D3DKMDT_VIDEO_SIGNAL_INFO *signal,
    const osvgpu_wddm_display_mode *mode)
{
    signal->VideoStandard = D3DKMDT_VSS_OTHER;
    signal->TotalSize.cx = mode->total_width;
    signal->TotalSize.cy = mode->total_height;
    signal->ActiveSize.cx = mode->width;
    signal->ActiveSize.cy = mode->height;
    signal->VSyncFreq.Numerator = mode->hz;
    signal->VSyncFreq.Denominator = 1;
    signal->HSyncFreq.Numerator = mode->total_height * mode->hz;
    signal->HSyncFreq.Denominator = 1;
    signal->PixelRate = (SIZE_T)osvgpu_wddm_pixel_rate(mode);
    signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}
