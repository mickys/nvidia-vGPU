#include "desktop_acquisition.h"
#include <cfgmgr32.h>
#include <setupapi.h>

static bool hosts(bool terminal_only)
{
    DWORD session;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !session)
        return false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W process = {.dwSize = sizeof(process)};
    bool terminal = false;
    for (BOOL have = Process32FirstW(snapshot, &process); have;
         have = Process32NextW(snapshot, &process)) {
        DWORD owner;
        if (!ProcessIdToSessionId(process.th32ProcessID, &owner) || owner != session)
            continue;
        bool is_terminal = image_is(&process, L"WindowsTerminal.exe");
        terminal |= is_terminal;
        if (!terminal_only && (is_terminal || image_is(&process, L"OpenConsole.exe") ||
                               image_is(&process, L"conhost.exe")))
            printf(" %ls(%lu)", process.szExeFile, process.th32ProcessID);
    }
    CloseHandle(snapshot);
    return terminal;
}

static bool displays(void)
{
    const GUID display = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    HDEVINFO devices = SetupDiGetClassDevsW(&display, NULL, NULL, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE)
        return false;
    SP_DEVINFO_DATA info = {.cbSize = sizeof(info)};
    DWORD index = 0;
    for (; SetupDiEnumDeviceInfo(devices, index, &info); ++index) {
        wchar_t name[512] = L"(unnamed)";
        if (!SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_FRIENDLYNAME, NULL,
                                              (BYTE *)name, sizeof(name), NULL))
            SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_DEVICEDESC, NULL,
                                               (BYTE *)name, sizeof(name), NULL);
        ULONG status, problem;
        CONFIGRET rc = CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0);
        if (rc == CR_SUCCESS)
            printf("display %ls: %s (problem=%lu)\n", name, status & DN_HAS_PROBLEM ? "Error" : "OK", problem);
        else
            printf("display %ls: Unknown (query=%lu)\n", name, rc);
    }
    bool complete = index != 0 && GetLastError() == ERROR_NO_MORE_ITEMS;
    SetupDiDestroyDeviceInfoList(devices);
    return complete;
}

int main(void)
{
    wchar_t cmd[MAX_PATH];
    UINT length = GetSystemDirectoryW(cmd, MAX_PATH);
    if (!length || length >= MAX_PATH - 8)
        return 1;
    wcscat(cmd, L"\\cmd.exe");
    for (unsigned launch = 1; launch <= 5; ++launch) {
        STARTUPINFOW startup = {.cb = sizeof(startup)};
        PROCESS_INFORMATION child;
        wchar_t args[] = L"cmd.exe /d /c ping -n 7 127.0.0.1 >nul";
        if (!CreateProcessW(cmd, args, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &startup, &child)) {
            fprintf(stderr, "console launch %u failed: %lu\n", launch, GetLastError());
            return 1;
        }
        CloseHandle(child.hThread);
        Sleep(4000);
        printf("launch %u hosts:", launch);
        hosts(false);
        puts("");
        DWORD code;
        DWORD wait = WaitForSingleObject(child.hProcess, 30000);
        bool closed = wait == WAIT_OBJECT_0 && GetExitCodeProcess(child.hProcess, &code) && code == 0;
        if (wait != WAIT_OBJECT_0)
            TerminateProcess(child.hProcess, 1);
        CloseHandle(child.hProcess);
        if (!closed)
            return 1;
        Sleep(10000);
        printf("launch %u closed, terminal still running: %s\n", launch, hosts(true) ? "True" : "False");
        fflush(stdout);
    }
    if (!displays())
        return 1;
    puts("RESULT reason14 console PASS\nEXIT 0");
    return 0;
}
