/* Force-update only the assigned NVIDIA vGPU PCI match to the test WDDM INF. */
#include <windows.h>
#include <newdev.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    static const WCHAR hardware_id[] =
        L"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE";
    WCHAR inf_path[MAX_PATH];
    BOOL reboot_required = FALSE;
    int converted;

    if (argc != 2) {
        fprintf(stderr, "usage: osvgpu-install-wddm.exe <absolute-inf-path>\n");
        return 2;
    }
    converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, argv[1], -1,
                                    inf_path, sizeof(inf_path) / sizeof(inf_path[0]));
    if (converted == 0) {
        fprintf(stderr, "invalid UTF-8 INF path (error %lu)\n", GetLastError());
        return 2;
    }

    if (!UpdateDriverForPlugAndPlayDevicesW(NULL, hardware_id, inf_path,
                                             INSTALLFLAG_FORCE |
                                             INSTALLFLAG_NONINTERACTIVE,
                                             &reboot_required)) {
        fprintf(stderr, "forced PnP update failed (error %lu)\n", GetLastError());
        return 1;
    }
    printf("forced PnP update succeeded; reboot_required=%u\n",
           reboot_required ? 1u : 0u);
    return reboot_required ? 3 : 0;
}
