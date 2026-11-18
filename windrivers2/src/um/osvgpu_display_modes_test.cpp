#include <windows.h>
#include <stdio.h>
#include <wchar.h>

int wmain()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool found = false;
    int result = 1;
    for (DWORD index = 0; ; ++index) {
        DISPLAY_DEVICEW display = {};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(nullptr, index, &display, 0)) break;
        wprintf(L"Display=%ls Description=%ls Flags=0x%08lx Id=%ls\n",
            display.DeviceName, display.DeviceString, display.StateFlags,
            display.DeviceID);
        if (wcsstr(display.DeviceString, L"Open Source vGPU") == nullptr) continue;
        found = true;
        const DWORD specials[] = {ENUM_CURRENT_SETTINGS, ENUM_REGISTRY_SETTINGS};
        for (DWORD special : specials) {
            DEVMODEW mode = {};
            mode.dmSize = sizeof(mode);
            BOOL ok = EnumDisplaySettingsExW(display.DeviceName, special, &mode, 0);
            printf("Settings=%lu Success=%u Error=%lu Size=%u Extra=%u Fields=0x%08lx Mode=%lux%lu Bpp=%lu Hz=%lu Position=%ld,%ld\n",
                special, ok, ok ? 0 : GetLastError(), mode.dmSize,
                mode.dmDriverExtra, mode.dmFields, mode.dmPelsWidth,
                mode.dmPelsHeight, mode.dmBitsPerPel, mode.dmDisplayFrequency,
                mode.dmPosition.x, mode.dmPosition.y);
        }
        DWORD count = 0;
        for (DWORD mode_index = 0; mode_index < 256; ++mode_index) {
            DEVMODEW mode = {};
            mode.dmSize = sizeof(mode);
            if (!EnumDisplaySettingsExW(display.DeviceName, mode_index, &mode, 0)) break;
            ++count;
            printf("Mode[%lu]=%lux%lu Bpp=%lu Hz=%lu Flags=0x%08lx Fields=0x%08lx\n",
                mode_index, mode.dmPelsWidth, mode.dmPelsHeight, mode.dmBitsPerPel,
                mode.dmDisplayFrequency, mode.dmDisplayFlags, mode.dmFields);
            if (mode.dmPelsWidth == 800 && mode.dmPelsHeight == 600 &&
                mode.dmBitsPerPel == 32 && mode.dmDisplayFrequency == 60) {
                mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL |
                    DM_DISPLAYFREQUENCY | DM_POSITION;
                mode.dmPosition.x = GetSystemMetrics(SM_CXVIRTUALSCREEN);
                mode.dmPosition.y = 0;
                LONG status = ChangeDisplaySettingsExW(display.DeviceName,
                    &mode, nullptr, CDS_TEST, nullptr);
                printf("ChangeDisplaySettingsTest=%ld Position=%ld,%ld\n",
                    status, mode.dmPosition.x, mode.dmPosition.y);
                if (status == DISP_CHANGE_SUCCESSFUL) result = 0;
            }
        }
        printf("EnumeratedModes=%lu\n", count);
    }
    printf("FoundOsVgpu=%u ModeProbeExit=%d\n", found, result);
    return result;
}
