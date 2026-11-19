/* Force-update only the assigned NVIDIA vGPU PCI match to the test WDDM INF. */
#include <windows.h>
#include <newdev.h>
#include <stdio.h>

int wmain(int argc, wchar_t **argv)
{
    static const WCHAR hardware_id[] =
        L"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE";
    BOOL reboot_required = FALSE;

    if (argc != 2) {
        fprintf(stderr, "usage: osvgpu-install-wddm.exe <absolute-inf-path>\n");
        return 2;
    }
    if (!UpdateDriverForPlugAndPlayDevicesW(NULL, hardware_id, argv[1],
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
