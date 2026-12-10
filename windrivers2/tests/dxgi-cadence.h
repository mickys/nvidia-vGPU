/* Included by dxgi-dup.c after capture-pixel.h. */
typedef struct cadence_writer {
    HWND window;
    IDXGIOutput *output;
    volatile LONG stop;
} cadence_writer;

static DWORD WINAPI draw_counters(void *arg)
{
    cadence_writer *writer = arg;
    for (UINT n = 1; !InterlockedCompareExchange(&writer->stop, 0, 0); ++n) {
        if (FAILED(result("WaitForVBlank", IDXGIOutput_WaitForVBlank(writer->output)))) return 1;
        HDC dc = GetDC(writer->window);
        if (!dc) return 1;
        /* The decimal label occupies the top edge. The centre carries the
         * same counter in R:G with a constant blue validation byte. */
        COLORREF colour = RGB(n & 255, (n >> 8) & 255, 0xad);
        RECT rect = {0, 0, 96, 96};
        SetDCBrushColor(dc, colour);
        char label[32];
        int len = snprintf(label, sizeof(label), "%u", n);
        BOOL ok = FillRect(dc, &rect, GetStockObject(DC_BRUSH)) &&
                  TextOutA(dc, 0, 0, label, len) && GdiFlush();
        ReleaseDC(writer->window, dc);
        if (!ok) return 1;
    }
    return 0;
}

/* Return -1 on failure, zero during window startup, one for a decoded frame. */
static int read_counter(IDXGIResource *frame, ID3D11DeviceContext *ctx,
    ID3D11Texture2D *stage, const DXGI_OUTPUT_DESC *out, POINT centre, UINT *counter)
{
    ID3D11Texture2D *texture;
    if (FAILED(result("QueryTexture", IDXGIResource_QueryInterface(frame,
            &IID_ID3D11Texture2D, (void **)&texture)))) return -1;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc(texture, &desc);
    POINT p = capture_texel(out->Rotation, desc.Width, desc.Height,
        centre.x - out->DesktopCoordinates.left, centre.y - out->DesktopCoordinates.top);
    if ((UINT)p.x >= desc.Width || (UINT)p.y >= desc.Height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        ID3D11Texture2D_Release(texture);
        return -1;
    }
    D3D11_BOX box = {(UINT)p.x, (UINT)p.y, 0, (UINT)p.x+1, (UINT)p.y+1, 1};
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)stage, 0, 0, 0, 0,
                                              (ID3D11Resource *)texture, 0, &box);
    ID3D11Texture2D_Release(texture);
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(result("MapCounter", ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stage,
                                                            0, D3D11_MAP_READ, 0, &mapped)))) return -1;
    const BYTE *pixel = mapped.pData;
    int valid = pixel[0] == 0xad;
    *counter = pixel[1] * 256u + pixel[2];
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stage, 0);
    return valid;
}

static int compare_ticks(const void *left, const void *right)
{
    LONGLONG a = *(const LONGLONG *)left, b = *(const LONGLONG *)right;
    return (a > b) - (a < b);
}

/* DXGI can report disjoint or unavailable statistics. Keep the HRESULT
 * and use duplication timestamps independently for the interval summary. */
static void frame_statistics(IDXGIOutput *output, const char *phase)
{
    DXGI_FRAME_STATISTICS stats;
    if (SUCCEEDED(result("GetFrameStatistics", IDXGIOutput_GetFrameStatistics(output, &stats))))
        printf("%s presents=%u present_refresh=%u sync_refresh=%u sync_qpc=%lld\n",
               phase, stats.PresentCount, stats.PresentRefreshCount, stats.SyncRefreshCount,
               stats.SyncQPCTime.QuadPart);
    DWM_TIMING_INFO timing = {.cbSize = sizeof(timing)};
    if (SUCCEEDED(result("DwmGetCompositionTimingInfo", DwmGetCompositionTimingInfo(NULL, &timing))))
        printf("%s DWM refresh=%u/%u period_qpc=%lld displayed=%llu dropped=%llu missed=%llu\n",
               phase, timing.rateRefresh.uiNumerator, timing.rateRefresh.uiDenominator,
               (long long)timing.qpcRefreshPeriod, timing.cFramesDisplayed,
               timing.cFramesDropped, timing.cFramesMissed);
}

static int cadence(ID3D11Device *dev, ID3D11DeviceContext *ctx, IDXGIOutput *output,
    IDXGIOutputDuplication *dup, const DXGI_OUTPUT_DESC *out, HWND window, POINT centre)
{
    D3D11_TEXTURE2D_DESC desc = {.Width=1, .Height=1, .MipLevels=1, .ArraySize=1,
        .Format=DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc={1,0}, .Usage=D3D11_USAGE_STAGING,
        .CPUAccessFlags=D3D11_CPU_ACCESS_READ};
    ID3D11Texture2D *stage;
    if (FAILED(result("CreateCounterStaging", ID3D11Device_CreateTexture2D(dev, &desc, NULL, &stage)))) return 1;
    LARGE_INTEGER freq;
    if (!QueryPerformanceFrequency(&freq)) return 1;
    DXGI_OUTDUPL_DESC desktop;
    IDXGIOutputDuplication_GetDesc(dup, &desktop);
    printf("cadence mode=%ux%u refresh=%u/%u qpc_hz=%lld\n", desktop.ModeDesc.Width,
           desktop.ModeDesc.Height, desktop.ModeDesc.RefreshRate.Numerator,
           desktop.ModeDesc.RefreshRate.Denominator, freq.QuadPart);
    frame_statistics(output, "begin");
    cadence_writer writer = {window, output, 0};
    HANDLE thread = CreateThread(NULL, 0, draw_counters, &writer, 0, NULL);
    if (!thread) return 1;
    LONGLONG prev_time = 0, intervals[299];
    unsigned frames = 0, distinct_intervals = 0, previous = 0, duplicates = 0, missed = 0;
    unsigned pointer_only = 0, timeouts = 0, accumulated = 0;
    ULONGLONG start = GetTickCount64();
    while (frames < 300 && GetTickCount64() - start < 45000 &&
           WaitForSingleObject(thread, 0) == WAIT_TIMEOUT) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        IDXGIResource *frame;
        DXGI_OUTDUPL_FRAME_INFO info;
        HRESULT hr = result("AcquireNextFrame", IDXGIOutputDuplication_AcquireNextFrame(dup, 200, &info, &frame));
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) { ++timeouts; continue; }
        if (FAILED(hr)) break;
        UINT n = 0;
        int valid = 0;
        if (info.LastPresentTime.QuadPart)
            valid = read_counter(frame, ctx, stage, out, centre, &n);
        else
            ++pointer_only;
        IDXGIResource_Release(frame);
        if (FAILED(result("ReleaseFrame", IDXGIOutputDuplication_ReleaseFrame(dup))) || valid < 0) break;
        if (!valid) {
            if (frames && info.LastPresentTime.QuadPart) break;
            continue;
        }
        accumulated += info.AccumulatedFrames;
        if (frames && n == previous) ++duplicates;
        else {
            if (frames) {
                if (n < previous || info.LastPresentTime.QuadPart <= prev_time) break;
                missed += n - previous - 1;
                intervals[distinct_intervals++] = info.LastPresentTime.QuadPart - prev_time;
            }
            previous = n;
            prev_time = info.LastPresentTime.QuadPart;
        }
        ++frames;
    }
    InterlockedExchange(&writer.stop, 1);
    /* A blocked driver wait must not keep the probe or its stack alive. */
    if (WaitForSingleObject(thread, 2000) != WAIT_OBJECT_0) ExitProcess(1);
    DWORD code;
    BOOL writer_ok = GetExitCodeThread(thread, &code) && !code;
    CloseHandle(thread);
    frame_statistics(output, "end");
    ID3D11Texture2D_Release(stage);
    printf("cadence frames=%u duplicate=%u missed=%u pointer_only=%u timeout=%u accumulated=%u\n",
           frames, duplicates, missed, pointer_only, timeouts, accumulated);
    if (distinct_intervals) {
        qsort(intervals, distinct_intervals, sizeof(*intervals), compare_ticks);
        printf("distinct intervals ms n=%u min=%.3f p50=%.3f p95=%.3f max=%.3f\n", distinct_intervals,
               intervals[0]*1000.0/freq.QuadPart, intervals[(distinct_intervals-1)/2]*1000.0/freq.QuadPart,
               intervals[(distinct_intervals*95+99)/100-1]*1000.0/freq.QuadPart,
               intervals[distinct_intervals-1]*1000.0/freq.QuadPart);
    }
    if (frames != 300 || !distinct_intervals || !writer_ok) return 1;
    puts("RESULT dxgi-cadence PASS");
    return 0;
}
