/* Force-update only the assigned NVIDIA vGPU PCI match to the test WDDM INF. */
#include <windows.h>
#include <newdev.h>
#include <stdio.h>

#ifdef OSVGPU_NVUMD_ENV
#include "cuda_env_install.h"
#endif

int wmain(int argc, wchar_t **argv)
{
    static const WCHAR hardware_id[] =
        L"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE";
    BOOL reboot_required = FALSE;

#ifdef OSVGPU_NVUMD_ENV
    BOOL uninstall = argc == 3 && !wcscmp(argv[1], L"--uninstall");
    if (argc != 2 && !uninstall) {
#else
    if (argc != 2) {
#endif
        fprintf(stderr, "usage: osvgpu-install-wddm.exe <absolute-inf-path>\n");
        return 2;
    }
#ifdef OSVGPU_NVUMD_ENV
    HINF env_inf=open_cuda_inf();
    if (env_inf==INVALID_HANDLE_VALUE) {
        fprintf(stderr,"cannot open nvumd setup INF (error %lu)\n",GetLastError());
        return 1;
    }
    if (uninstall) {
        const WCHAR *base = wcsrchr(argv[2], L'\\');
        if (!base || _wcsicmp(base + 1, L"osvgpu-wddm.inf")) {
            fprintf(stderr, "expected the fully qualified osvgpu-wddm.inf for removal\n");
            SetupCloseInfFile(env_inf);
            return 2;
        }
        typedef BOOL (WINAPI *remove_driver_fn)(HWND, LPCWSTR, DWORD, PBOOL);
        remove_driver_fn remove_driver = (remove_driver_fn)(void *)GetProcAddress(
            GetModuleHandleW(L"newdev.dll"), "DiUninstallDriverW");
        if (!remove_driver || !remove_driver(NULL, argv[2], 0, &reboot_required)) {
            fprintf(stderr, "PnP uninstall failed (error %lu)\n", GetLastError());
            SetupCloseInfFile(env_inf);
            return 1;
        }
        LONG rc = change_cuda_env(env_inf, TRUE);
        SetupCloseInfFile(env_inf);
        printf("driver removed; CUDA cleanup status=%ld reboot_required=%u\n", rc, reboot_required ? 1u : 0u);
        return rc ? 1 : (reboot_required ? 3 : 0);
    }
    BOOL remove = !wcscmp(argv[1],L"--remove-cuda-workaround");
    if (remove || !wcscmp(argv[1],L"--install-cuda-workaround")) {
        LONG rc=change_cuda_env(env_inf,remove);
        SetupCloseInfFile(env_inf);
        printf("%s CUDA workaround status=%ld\n",remove ? "remove" : "install",rc);
        return rc!=ERROR_SUCCESS;
    }
#endif
    if (!UpdateDriverForPlugAndPlayDevicesW(NULL, hardware_id, argv[1],
                                             INSTALLFLAG_FORCE |
                                             INSTALLFLAG_NONINTERACTIVE,
                                             &reboot_required)) {
        fprintf(stderr, "forced PnP update failed (error %lu)\n", GetLastError());
        return 1;
    }
#ifdef OSVGPU_NVUMD_ENV
    LONG rc=change_cuda_env(env_inf,FALSE);
    SetupCloseInfFile(env_inf);
    if (rc) {
        fprintf(stderr,"PnP update succeeded; CUDA environment setup failed (error %ld)\n",rc);
        return 1;
    }
#endif
    printf("forced PnP update succeeded; reboot_required=%u\n",
           reboot_required ? 1u : 0u);
    return reboot_required ? 3 : 0;
}
