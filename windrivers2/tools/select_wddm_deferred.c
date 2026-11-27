// SPDX-License-Identifier: MIT
/* Bind an already staged display package to one device without restarting it.
 *
 * The miniport cannot survive a live restart or a warm reboot: the host vGPU
 * worker keeps the previous ring buffers and the next start fails with Code 43.
 * This tool selects the package for the next cold boot. Stage the package with
 * "pnputil /add-driver" first, run this, disable Fast Startup, then
 * shut the guest down cleanly and cold start it.
 *
 * usage: osvgpu-select-deferred <device-instance-id> <published-inf> <version>
 *   e.g. "PCI\VEN_10DE&...\4&..." C:\Windows\INF\oem9.inf 2026.11.27.357
 */
#include <windows.h>
#include <setupapi.h>
#include <stdio.h>
#include <wchar.h>

#define OSVGPU_DI_DONOTCALLCONFIGMGR 0x00020000

static int fail(const char *what)
{
    fprintf(stderr, "%s failed (error %lu)\n", what, GetLastError());
    return 1;
}

int wmain(int argc, wchar_t **argv)
{
    unsigned part[4];
    wchar_t trailing;
    if (argc != 4 || swscanf(argv[3], L"%u.%u.%u.%u%lc", &part[0], &part[1],
                             &part[2], &part[3], &trailing) != 4 ||
        part[0] > 0xffff || part[1] > 0xffff || part[2] > 0xffff || part[3] > 0xffff) {
        fprintf(stderr, "usage: osvgpu-select-deferred <device-instance-id> <published-inf> <a.b.c.d>\n");
        return 2;
    }
    const ULONGLONG wanted = ((ULONGLONG)part[0] << 48) | ((ULONGLONG)part[1] << 32) |
                             ((ULONGLONG)part[2] << 16) | part[3];

    HDEVINFO set = SetupDiCreateDeviceInfoList(NULL, NULL);
    if (set == INVALID_HANDLE_VALUE)
        return fail("SetupDiCreateDeviceInfoList");
    SP_DEVINFO_DATA device = { .cbSize = sizeof(device) };
    if (!SetupDiOpenDeviceInfoW(set, argv[1], NULL, 0, &device))
        return fail("SetupDiOpenDeviceInfo");

    SP_DEVINSTALL_PARAMS_W params = { .cbSize = sizeof(params) };
    if (!SetupDiGetDeviceInstallParamsW(set, &device, &params))
        return fail("SetupDiGetDeviceInstallParams");
    /* DONOTCALLCONFIGMGR keeps the running device untouched; NEEDREBOOT
     * records that the new binding starts at the next boot. */
    params.Flags |= DI_ENUMSINGLEINF | DI_QUIETINSTALL |
                    OSVGPU_DI_DONOTCALLCONFIGMGR | DI_NEEDREBOOT;
    if (wcslen(argv[2]) >= ARRAYSIZE(params.DriverPath)) {
        fprintf(stderr, "INF path is too long\n");
        return 2;
    }
    wcscpy(params.DriverPath, argv[2]);
    if (!SetupDiSetDeviceInstallParamsW(set, &device, &params))
        return fail("SetupDiSetDeviceInstallParams");
    if (!SetupDiBuildDriverInfoList(set, &device, SPDIT_COMPATDRIVER))
        return fail("SetupDiBuildDriverInfoList");

    SP_DRVINFO_DATA_V2_W driver = { .cbSize = sizeof(driver) };
    BOOL found = FALSE;
    for (DWORD index = 0; SetupDiEnumDriverInfoW(set, &device, SPDIT_COMPATDRIVER,
                                                 index, &driver); index++) {
        union {
            SP_DRVINFO_DETAIL_DATA_W data;
            BYTE bytes[16384];
        } detail;
        detail.data.cbSize = sizeof(detail.data);
        if (!SetupDiGetDriverInfoDetailW(set, &device, &driver, &detail.data,
                                         sizeof(detail), NULL))
            return fail("SetupDiGetDriverInfoDetail");
        if (driver.DriverVersion == wanted && !_wcsicmp(detail.data.InfFileName, argv[2])) {
            wprintf(L"Selected node: %ls Section=%ls INF=%ls Version=%ls\n",
                    driver.Description, detail.data.SectionName,
                    detail.data.InfFileName, argv[3]);
            found = TRUE;
            break;
        }
    }
    if (!found) {
        fprintf(stderr, "no compatible driver node in that INF has the requested version\n");
        return 1;
    }
    if (!SetupDiSetSelectedDriverW(set, &device, &driver))
        return fail("SetupDiSetSelectedDriver");

    if (!SetupDiCallClassInstaller(DIF_INSTALLDEVICE, set, &device))
        return fail("DIF_INSTALLDEVICE");

    if (!SetupDiGetDeviceInstallParamsW(set, &device, &params))
        return fail("SetupDiGetDeviceInstallParams");
    printf("InstallFlags=0x%08lX NeedReboot=%u\n", params.Flags,
           (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)) ? 1u : 0u);
    SetupDiDestroyDeviceInfoList(set);
    return 0;
}
