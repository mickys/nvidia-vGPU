#include "capture-mode.h"
#include <algorithm>
#include <array>
#include <vector>
#include <dwmapi.h>

namespace readback {
constexpr unsigned count = 200;
enum Phase { copy, flush, map, client_copy, unmap, acquire, release, gdi_paint, dwm_flush, phases };
using Samples = std::array<std::array<LONGLONG, count>, phases>;

static LONGLONG ticks()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static void summarize(Samples &s, bool desktop, UINT width, UINT height)
{
    static const char *names[] = {"CopyResource","Flush","Map","client_memcpy","Unmap",
                                  "AcquireNextFrame","ReleaseFrame","PatBlt+GdiFlush","DwmFlush"};
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    for (unsigned p = 0; p < (desktop ? phases : acquire); ++p) {
        auto &v = s[p];
        std::sort(v.begin(), v.end());
        const double ms = 1000.0 / freq.QuadPart;
        printf("RESULT source=%s size=%ux%u phase=%s n=%u p50_ms=%.4f p95_ms=%.4f p99_ms=%.4f max_ms=%.4f\n",
            desktop ? "desktop" : "render", width, height, names[p], count,
            ms*v[99], ms*v[189], ms*v[197], ms*v.back());
    }
}

static bool measure(ID3D11DeviceContext *ctx, ID3D11Texture2D *src, ID3D11Texture2D *stage,
    UINT w, UINT h, std::vector<BYTE> &pixels, unsigned i, Samples &s)
{
    LONGLONG t = ticks();
    ctx->CopyResource(stage, src);
    LONGLONG a = ticks();
    ctx->Flush();
    LONGLONG b = ticks();
    D3D11_MAPPED_SUBRESOURCE m{};
    HRESULT hr = ctx->Map(stage, 0, D3D11_MAP_READ, 0, &m);
    LONGLONG c = ticks();
    if (FAILED(hr)) { result("Map", hr); return false; }
    bool ok = m.pData && m.RowPitch >= w * 4;
    if (ok) {
        for (UINT y = 0; y < h; ++y)
            memcpy(pixels.data() + size_t(y)*w*4, static_cast<const BYTE*>(m.pData) + size_t(y)*m.RowPitch, w*4);
    }
    LONGLONG d = ticks();
    ctx->Unmap(stage, 0);
    s[unmap][i] = ticks()-d;
    s[copy][i] = a-t;
    s[flush][i] = b-a;
    s[map][i] = c-b;
    s[client_copy][i] = d-c;
    return ok;
}

/* The passive POST worker snapshots actual successful CRTC notifications.
 * Optional on older drivers. Compare two snapshots from this mode only. */
struct KmdSample {
    ULONGLONG time, reports, early, skipped, period, enabled, late, short_gaps, double_gaps, long_gaps;
};

static bool read_kmd_sample(KmdSample &sample)
{
    DWORD bytes = sizeof(sample);
    const LONG status = RegGetValueW(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters", L"CaptureVsyncSampleV1",
        RRF_RT_REG_BINARY, nullptr, &sample, &bytes);
    return status == ERROR_SUCCESS && bytes == sizeof(sample);
}

/* A separate active composition window keeps this sampling pass outside
 * the staging benchmark. Skipped refreshes remain visible in the raw gaps. */
static void composition_timing(HDC dc, DWORD width, DWORD height)
{
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const LONGLONG start = ticks();
    DWM_TIMING_INFO first{}, previous{};
    std::vector<double> gaps;
    KmdSample kmd_start{}, kmd_end{};
    KmdSample initial{};
    read_kmd_sample(initial);
    bool have_start = false;
    LONGLONG next_sample = start;
    ULONGLONG skipped = 0;
    unsigned polls = 0;
    do {
        if (!PatBlt(dc, 0, 0, 64, 64, polls & 1 ? WHITENESS : BLACKNESS) || !GdiFlush()) {
            puts("RESULT composition_timing paint failed");
            return;
        }
        HRESULT hr = DwmFlush();
        if (FAILED(hr)) { result("timing.DwmFlush", hr); return; }
        DWM_TIMING_INFO info{};
        info.cbSize = sizeof(info);
        hr = DwmGetCompositionTimingInfo(nullptr, &info);
        if (FAILED(hr)) { result("DwmGetCompositionTimingInfo", hr); return; }
        if (!have_start && ticks() >= next_sample) {
            have_start = read_kmd_sample(kmd_start) && kmd_start.time > initial.time && kmd_start.enabled;
            next_sample = ticks() + freq.QuadPart / 4;
        }
        if (!polls) first = info;
        else if (info.qpcVBlank < previous.qpcVBlank || info.cRefresh < previous.cRefresh) {
            puts("RESULT composition_timing clock reset");
            return;
        } else if (info.qpcVBlank > previous.qpcVBlank) {
            gaps.push_back(1000. * (info.qpcVBlank - previous.qpcVBlank) / freq.QuadPart);
            const auto refreshes = info.cRefresh - previous.cRefresh;
            if (refreshes > 1) skipped += refreshes - 1;
        }
        previous = info;
        ++polls;
    } while (ticks() - start < 5 * freq.QuadPart);
    printf("RESULT DWM size=%lux%lu elapsed_ms=%.1f refresh=%u/%u compose=%u/%u period_ms=%.4f "
           "qpc_frequency=%lld qpcVBlank=%llu..%llu refresh_count=%llu..%llu "
           "presented_confirmed=%llu..%llu displayed=%llu..%llu dropped=%llu..%llu\n",
           width, height, 1000. * (ticks()-start) / freq.QuadPart,
           previous.rateRefresh.uiNumerator, previous.rateRefresh.uiDenominator,
           previous.rateCompose.uiNumerator, previous.rateCompose.uiDenominator,
           1000. * previous.qpcRefreshPeriod / freq.QuadPart, freq.QuadPart,
           (unsigned long long)first.qpcVBlank, (unsigned long long)previous.qpcVBlank,
           first.cRefresh, previous.cRefresh, first.cFrameConfirmed, previous.cFrameConfirmed,
           first.cFramesDisplayed, previous.cFramesDisplayed, first.cFramesDropped, previous.cFramesDropped);
    if (have_start && read_kmd_sample(kmd_end) && kmd_end.time > kmd_start.time &&
        kmd_end.period == kmd_start.period && kmd_start.enabled && kmd_end.enabled &&
        kmd_end.reports >= kmd_start.reports && kmd_end.early >= kmd_start.early &&
        kmd_end.skipped >= kmd_start.skipped && kmd_end.late >= kmd_start.late &&
        kmd_end.short_gaps >= kmd_start.short_gaps && kmd_end.double_gaps >= kmd_start.double_gaps &&
        kmd_end.long_gaps >= kmd_start.long_gaps) {
        printf("RESULT KMD CRTC notifications=%llu window_ms=%.2f hz=%.3f early_rearms=%llu "
               "elapsed_blanks_skipped=%llu period_100ns=%llu late_rearms=%llu "
               "gaps_lt_1.5T=%llu gaps_1.5T_to_2.5T=%llu gaps_ge_2.5T=%llu\n",
               kmd_end.reports-kmd_start.reports, (kmd_end.time-kmd_start.time)/10000.,
               1.e7 * (kmd_end.reports-kmd_start.reports)/(kmd_end.time-kmd_start.time),
               kmd_end.early-kmd_start.early, kmd_end.skipped-kmd_start.skipped, kmd_end.period, kmd_end.late-kmd_start.late,
               kmd_end.short_gaps-kmd_start.short_gaps, kmd_end.double_gaps-kmd_start.double_gaps,
               kmd_end.long_gaps-kmd_start.long_gaps);
    } else puts("INFO KMD CRTC sample unavailable or changed mode");
    std::sort(gaps.begin(), gaps.end());
    printf("RESULT DWM observed_qpcVBlank_gaps=%zu polls=%u unobserved_refreshes=%llu",
           gaps.size(), polls, skipped);
    if (!gaps.empty()) {
        const auto n = gaps.size();
        printf(" p50_ms=%.4f p95_ms=%.4f max_ms=%.4f",
               gaps[(n-1)/2], gaps[(95*n+99)/100-1], gaps.back());
    }
    puts("");
}

struct AcquisitionWindow {
    IDXGIOutputDuplication *dup;
    volatile LONG stop;
};

static void print_intervals(const char *phase, std::vector<LONGLONG> &values, double ms)
{
    if (values.empty()) return;
    std::sort(values.begin(), values.end());
    const size_t n = values.size();
    printf("RESULT delivery phase=%s n=%zu p50_ms=%.3f p95_ms=%.3f max_ms=%.3f\n",
           phase, n, ms*values[(n-1)/2], ms*values[(95*n+99)/100-1], ms*values.back());
}

/* No staging texture or immediate context on this thread. Release each
 * acquired frame immediately while the producer runs the five-second pass. */
static DWORD WINAPI observe_delivery(void *arg)
{
    auto &window = *static_cast<AcquisitionWindow *>(arg);
    std::vector<LONGLONG> waits, intervals, ages;
    unsigned timeouts = 0, pointer_only = 0, accumulated = 0;
    LONGLONG previous = 0;
    while (!InterlockedCompareExchange(&window.stop, 0, 0)) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> frame;
        const LONGLONG start = ticks();
        HRESULT hr = window.dup->AcquireNextFrame(100, &info, &frame);
        const LONGLONG end = ticks();
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) { ++timeouts; continue; }
        if (FAILED(hr)) { result("delivery.AcquireNextFrame", hr); return 1; }
        frame.Reset();
        hr = window.dup->ReleaseFrame();
        if (FAILED(hr)) { result("delivery.ReleaseFrame", hr); return 1; }
        const LONGLONG presented = info.LastPresentTime.QuadPart;
        if (!presented) { ++pointer_only; continue; }
        waits.push_back(end - start);
        accumulated += info.AccumulatedFrames;
        if (previous && presented > previous) intervals.push_back(presented - previous);
        if (end >= presented) ages.push_back(end - presented);
        previous = presented;
    }
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const double ms = 1000. / freq.QuadPart;
    printf("RESULT delivery images=%zu accumulated=%u pointer_only=%u timeout=%u\n",
           waits.size(), accumulated, pointer_only, timeouts);
    print_intervals("AcquireNextFrame", waits, ms);
    print_intervals("LastPresentTime-gap", intervals, ms);
    print_intervals("age-at-acquire", ages, ms);
    return waits.empty() ? 1 : 0;
}

static bool run(Display &target, DWORD w, DWORD h)
{
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> out;
    ComPtr<IDXGIOutput1> out1;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!locate(target, adapter, out) || FAILED(result("QueryOutput1", out.As(&out1))) ||
        FAILED(result("CreateDevice", D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)))) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w; desc.Height = h; desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> rt, stage;
    ComPtr<ID3D11RenderTargetView> view;
    if (FAILED(result("CreateRenderTarget", dev->CreateTexture2D(&desc, nullptr, &rt))) ||
        FAILED(result("CreateRTV", dev->CreateRenderTargetView(rt.Get(), nullptr, &view)))) return false;
    desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.BindFlags = 0;
    if (FAILED(result("CreateStaging", dev->CreateTexture2D(&desc, nullptr, &stage)))) return false;
    std::vector<BYTE> pixels(size_t(w)*h*4);
    Samples s{};
    for (unsigned i = 0; i < count; ++i) {
        float color[] = {float(i & 1),0,0,1};
        ctx->ClearRenderTargetView(view.Get(), color);
        if (!measure(ctx.Get(), rt.Get(), stage.Get(), w, h, pixels, i, s) ||
            pixels[2] != ((i & 1) ? 255 : 0) || pixels[3] != 255) return false;
    }
    summarize(s, false, w, h);
    ComPtr<IDXGIOutputDuplication> dup;
    DXGI_OUTPUT_DESC od{};
    if (FAILED(result("DuplicateOutput", out1->DuplicateOutput(dev.Get(), &dup))) ||
        FAILED(result("OutputDesc", out->GetDesc(&od)))) return false;
    HWND win = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"STATIC", L"",
        WS_VISIBLE | WS_POPUP, od.DesktopCoordinates.left+16, od.DesktopCoordinates.top+16,
        64, 64, nullptr, nullptr, nullptr, nullptr);
    if (!win) return false;
    UpdateWindow(win);
    HDC dc = GetDC(win);
    bool ok = dc != nullptr;
    if (dc) {
        AcquisitionWindow delivery{dup.Get(), 0};
        HANDLE thread = CreateThread(nullptr, 0, observe_delivery, &delivery, 0, nullptr);
        if (thread) {
            composition_timing(dc, w, h);
            InterlockedExchange(&delivery.stop, 1);
            WaitForSingleObject(thread, INFINITE);
            DWORD exit_code = 1;
            ok = GetExitCodeThread(thread, &exit_code) && !exit_code;
            CloseHandle(thread);
        } else {
            result("delivery.CreateThread", HRESULT_FROM_WIN32(GetLastError()));
            ok = false;
        }
    }
    unsigned images = 0;
    unsigned black = 0, white = 0;
    for (unsigned attempts = 0; ok && images < count && attempts < count + 20; ++attempts) {
        const LONGLONG paint_start = ticks();
        ok = PatBlt(dc,0,0,64,64,attempts & 1 ? WHITENESS : BLACKNESS) && GdiFlush();
        if (!ok) break;
        const LONGLONG flush_start = ticks();
        HRESULT painted = DwmFlush();
        s[gdi_paint][images] = flush_start - paint_start;
        s[dwm_flush][images] = ticks() - flush_start;
        if (FAILED(painted)) { result("DwmFlush", painted); ok = false; break; }
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> frame;
        LONGLONG start = ticks();
        HRESULT hr = dup->AcquireNextFrame(500, &info, &frame);
        s[acquire][images] = ticks()-start;
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) { result("AcquireNextFrame", hr); ok = false; break; }
        if (info.LastPresentTime.QuadPart) {
            ComPtr<ID3D11Texture2D> tex;
            HRESULT queried = frame.As(&tex);
            ok = SUCCEEDED(queried);
            if (!ok) result("QueryTexture", queried);
            if (ok) {
                D3D11_TEXTURE2D_DESC td;
                tex->GetDesc(&td);
                ok = td.Width == w && td.Height == h && td.Format == desc.Format &&
                    measure(ctx.Get(), tex.Get(), stage.Get(), w, h, pixels, images, s);
                if (ok) {
                    const BYTE *sample = pixels.data() + (size_t(32)*w+32)*4;
                    black += sample[0] == 0 && sample[1] == 0 && sample[2] == 0;
                    white += sample[0] == 255 && sample[1] == 255 && sample[2] == 255;
                }
            }
        }
        frame.Reset();
        start = ticks();
        hr = dup->ReleaseFrame();
        s[release][images] = ticks()-start;
        if (FAILED(hr)) { result("ReleaseFrame", hr); ok = false; }
        if (info.LastPresentTime.QuadPart) ++images;
    }
    if (dc) ReleaseDC(win, dc);
    DestroyWindow(win);
    if (!ok || images != count) return false;
    printf("INFO desktop image_samples=%u black=%u white=%u\n", images, black, white);
    summarize(s, true, w, h);
    return black && white;
}
}

int main()
{
    const Mode cases[] = {{1280,720,60}, {1920,1080,60}};
    if (!run_modes(cases, ARRAYSIZE(cases), 1, readback::run)) return 1;
    puts("RESULT readback-bench PASS");
    return 0;
}
