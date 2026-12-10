/* SPDX-License-Identifier: MIT */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

struct Mode {
    UINT32 width, height, hz, total_width, total_height;
};

static constexpr std::array<Mode, 5> modes{{
    {1280, 720, 60, 1650, 750},
    {1920, 1080, 30, 2200, 1125},
    {1920, 1080, 60, 2200, 1125},
    {2560, 1440, 30, 2800, 1500},
    {2560, 1440, 60, 2800, 1500},
}};

struct Config {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
};

static LONG query(Config &config)
{
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        UINT32 paths = 0, modes = 0;
        LONG status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes);
        if (status != ERROR_SUCCESS) return status;
        config.paths.resize(paths);
        config.modes.resize(modes);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, config.paths.data(),
                                    &modes, config.modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER) continue;
        config.paths.resize(status == ERROR_SUCCESS ? paths : 0);
        config.modes.resize(status == ERROR_SUCCESS ? modes : 0);
        return status;
    }
    return ERROR_INSUFFICIENT_BUFFER;
}

static LONG set(Config &config, UINT32 operation)
{
    return SetDisplayConfig(static_cast<UINT32>(config.paths.size()), config.paths.data(),
                            static_cast<UINT32>(config.modes.size()), config.modes.data(),
                            SDC_USE_SUPPLIED_DISPLAY_CONFIG | operation);
}

static bool same_adapter(LUID a, LUID b)
{
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

static bool same_path(const DISPLAYCONFIG_PATH_INFO &a, const DISPLAYCONFIG_PATH_INFO &b)
{
    return same_adapter(a.sourceInfo.adapterId, b.sourceInfo.adapterId) &&
        same_adapter(a.targetInfo.adapterId, b.targetInfo.adapterId) &&
        a.sourceInfo.id == b.sourceInfo.id && a.targetInfo.id == b.targetInfo.id;
}

static bool mode_indices_valid(const Config &config)
{
    if (config.paths.size() != 1) return false;
    const auto &path = config.paths.front();
    const UINT32 src = path.sourceInfo.modeInfoIdx, dst = path.targetInfo.modeInfoIdx;
    if (src >= config.modes.size() || dst >= config.modes.size()) return false;
    const auto &s = config.modes[src];
    const auto &t = config.modes[dst];
    return s.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
        t.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET &&
        s.id == path.sourceInfo.id && t.id == path.targetInfo.id &&
        same_adapter(s.adapterId, path.sourceInfo.adapterId) &&
        same_adapter(t.adapterId, path.targetInfo.adapterId);
}

static bool same_rate(DISPLAYCONFIG_RATIONAL a, DISPLAYCONFIG_RATIONAL b)
{
    return a.Denominator && b.Denominator &&
        uint64_t(a.Numerator) * b.Denominator == uint64_t(b.Numerator) * a.Denominator;
}

static LONG verify_config(const Config &expected, DISPLAYCONFIG_SOURCE_MODE *screen,
                          DISPLAYCONFIG_RATIONAL *refresh)
{
    Config current;
    LONG status = query(current);
    if (status != ERROR_SUCCESS) return status;
    if (!mode_indices_valid(current)) return ERROR_INVALID_DATA;

    const auto &p = expected.paths.front();
    const auto &q = current.paths.front();
    if (!same_path(p, q)) return ERROR_NOT_FOUND;
    const auto &s = expected.modes[p.sourceInfo.modeInfoIdx].sourceMode;
    const auto &a = current.modes[q.sourceInfo.modeInfoIdx].sourceMode;
    const auto &t = expected.modes[p.targetInfo.modeInfoIdx].targetMode.targetVideoSignalInfo;
    const auto &b = current.modes[q.targetInfo.modeInfoIdx].targetMode.targetVideoSignalInfo;
    if (screen) *screen = a;
    if (refresh) *refresh = b.vSyncFreq;
    if (s.width != a.width || s.height != a.height || s.pixelFormat != a.pixelFormat ||
        s.position.x != a.position.x || s.position.y != a.position.y ||
        p.targetInfo.rotation != q.targetInfo.rotation || p.targetInfo.scaling != q.targetInfo.scaling ||
        t.activeSize.cx != b.activeSize.cx || t.activeSize.cy != b.activeSize.cy ||
        t.totalSize.cx != b.totalSize.cx || t.totalSize.cy != b.totalSize.cy ||
        t.scanLineOrdering != b.scanLineOrdering || t.pixelRate != b.pixelRate ||
        !same_rate(t.vSyncFreq, b.vSyncFreq) || !same_rate(p.targetInfo.refreshRate, q.targetInfo.refreshRate))
        return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}

static Config requested(const Config &original, const Mode &mode)
{
    Config config = original;
    auto &path = config.paths.front();
    auto &source = config.modes[path.sourceInfo.modeInfoIdx].sourceMode;
    auto &target = config.modes[path.targetInfo.modeInfoIdx].targetMode.targetVideoSignalInfo;
    source.width = mode.width;
    source.height = mode.height;
    source.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    target.activeSize = {mode.width, mode.height};
    target.totalSize = {mode.total_width, mode.total_height};
    target.pixelRate = uint64_t(mode.total_width) * mode.total_height * mode.hz;
    target.hSyncFreq = {mode.total_height * mode.hz, 1};
    target.vSyncFreq = {mode.hz, 1};
    target.videoStandard = 255; /* D3DKMDT_VSS_OTHER in the miniport. */
    target.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
    path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
    path.targetInfo.refreshRate = target.vSyncFreq;
    path.targetInfo.scanLineOrdering = target.scanLineOrdering;
    return config;
}

struct Marker {
    COLORREF color;
};

static LRESULT CALLBACK marker_window(HWND window, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    } else if (msg == WM_PAINT) {
        auto *marker = reinterpret_cast<Marker *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        if (marker && dc) {
            SetDCBrushColor(dc, marker->color);
            FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, msg, wparam, lparam);
}

struct MarkerResult {
    LONG draw, read;
};

static MarkerResult draw_and_read(const DISPLAYCONFIG_SOURCE_MODE &screen, unsigned index)
{
    constexpr wchar_t name[] = L"OsvgpuDisplayModes677Marker";
    constexpr int side = 48;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpszClassName = name;
    cls.lpfnWndProc = marker_window;
    if (!RegisterClassW(&cls))
        return {static_cast<LONG>(GetLastError()), ERROR_CANCELLED};

    Marker marker{RGB(0x20 + index * 0x13, 0x91, 0xe7)};
    const int left = screen.position.x + int(screen.width / 2) - side / 2;
    const int top = screen.position.y + int(screen.height / 2) - side / 2;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                  name, L"", WS_POPUP | WS_VISIBLE,
                                  left, top, side, side, nullptr, nullptr, instance, &marker);
    MarkerResult result{window ? ERROR_SUCCESS : static_cast<LONG>(GetLastError()),
                        ERROR_CANCELLED};
    if (window) {
        if (!RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW)) {
            result.draw = ERROR_GEN_FAILURE;
        } else {
            const HRESULT flushed = DwmFlush();
            if (FAILED(flushed)) {
                result.draw = static_cast<LONG>(flushed);
            } else {
                HDC screen_dc = GetDC(nullptr);
                if (!screen_dc) {
                    result.read = ERROR_GEN_FAILURE;
                } else {
                    const COLORREF pixel = GetPixel(screen_dc, left + side / 2, top + side / 2);
                    result.read = pixel == marker.color ? ERROR_SUCCESS : ERROR_CRC;
                    ReleaseDC(nullptr, screen_dc);
                }
            }
        }
        DestroyWindow(window);
    }
    UnregisterClassW(name, instance);
    return result;
}

static void step(const char *name, const Mode &mode, LONG status)
{
    std::printf("STEP %s %ux%u@%u status=%ld\n", name, mode.width, mode.height, mode.hz, status);
    std::fflush(stdout);
}

static int finish(bool pass)
{
    std::printf("RESULT display_modes_677 %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

int main()
{
    SetProcessDPIAware();
    Config original;
    LONG status = query(original);
    if (status == ERROR_SUCCESS && !mode_indices_valid(original))
        status = ERROR_NOT_SUPPORTED; /* Qualification uses a single active path. */
    std::printf("STEP query-original status=%ld\n", status);
    if (status != ERROR_SUCCESS) return finish(false);

    const auto &source = original.paths.front().sourceInfo;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
    name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    name.header.size = sizeof(name);
    name.header.adapterId = source.adapterId;
    name.header.id = source.id;
    status = DisplayConfigGetDeviceInfo(&name.header);
    std::printf("STEP source-name %ls status=%ld\n", name.viewGdiDeviceName, status);
    if (status != ERROR_SUCCESS) return finish(false);

    std::array<bool, modes.size()> found{};
    for (DWORD i = 0;; ++i) {
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsExW(name.viewGdiDeviceName, i, &mode, 0)) break;
        std::printf("STEP enum %lux%lu@%lu bpp=%lu status=0\n",
                    mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency, mode.dmBitsPerPel);
        for (unsigned m = 0; m < modes.size(); ++m) {
            const auto &wanted = modes[m];
            if (mode.dmPelsWidth == wanted.width && mode.dmPelsHeight == wanted.height &&
                mode.dmDisplayFrequency == wanted.hz && mode.dmBitsPerPel == 32 &&
                !(mode.dmDisplayFlags & DM_INTERLACED))
                found[m] = true;
        }
    }

    bool pass = true;
    for (unsigned i = 0; i < modes.size(); ++i) {
        const auto &mode = modes[i];
        step("advertised", mode, found[i] ? ERROR_SUCCESS : ERROR_NOT_FOUND);
        pass = pass && found[i];
        Config trial = requested(original, mode);
        status = set(trial, SDC_VALIDATE);
        step("validate", mode, status);
        if (status != ERROR_SUCCESS) { pass = false; continue; }
        status = set(trial, SDC_APPLY | SDC_NO_OPTIMIZATION);
        step("apply", mode, status);
        if (status != ERROR_SUCCESS) { pass = false; continue; }
        DISPLAYCONFIG_SOURCE_MODE screen{};
        DISPLAYCONFIG_RATIONAL refresh{};
        status = verify_config(trial, &screen, &refresh);
        std::printf("STEP readback %ux%u@%u actual=%ux%u@%u/%u status=%ld\n",
                    mode.width, mode.height, mode.hz, screen.width, screen.height,
                    refresh.Numerator, refresh.Denominator, status);
        if (status != ERROR_SUCCESS) { pass = false; continue; }
        const auto marker = draw_and_read(screen, i);
        step("marker-draw", mode, marker.draw);
        step("marker-read", mode, marker.read);
        pass = pass && marker.draw == ERROR_SUCCESS && marker.read == ERROR_SUCCESS;
    }
    status = set(original, SDC_APPLY | SDC_NO_OPTIMIZATION);
    std::printf("STEP restore status=%ld\n", status);
    if (status == ERROR_SUCCESS) {
        status = verify_config(original, nullptr, nullptr);
        std::printf("STEP restore-readback status=%ld\n", status);
    }
    return finish(pass && status == ERROR_SUCCESS);
}
