/* SPDX-License-Identifier: MIT */
/* The virtual output's modes: progressive, 32-bit, 60 Hz. Nothing is scanned
 * out, so the totals only shape the software raster clock. They are the VESA
 * DMT totals (reduced blanking for 1280x800). Each pixel rate is total width x
 * total height x 60, so every mode has the same frame period. The first entry
 * is the preferred mode. Scaling is identity only: a path's source and target
 * sizes are always equal. */
typedef struct osvgpu_wddm_display_mode {
    ULONG width, height, total_width, total_height;
} osvgpu_wddm_display_mode;

static const osvgpu_wddm_display_mode osvgpu_wddm_display_modes[] = {
    {800, 600, 1056, 628},
    {1024, 768, 1344, 806},
    {1280, 800, 1440, 823},
    {1920, 1080, 2200, 1125},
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
    return (ULONGLONG)mode->total_width * mode->total_height * 60u;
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
    signal->VSyncFreq.Numerator = 60;
    signal->VSyncFreq.Denominator = 1;
    signal->HSyncFreq.Numerator = mode->total_height * 60u;
    signal->HSyncFreq.Denominator = 1;
    signal->PixelRate = (SIZE_T)osvgpu_wddm_pixel_rate(mode);
    signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}
