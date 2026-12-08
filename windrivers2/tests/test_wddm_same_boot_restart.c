/* SPDX-License-Identifier: MIT */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <devguid.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PATH_CAP 1024
#define UNKNOWN_PROBLEM ((ULONG)-1)

static GUID display_interface = {
    0x1ca05180, 0xa699, 0x450a, {0x9a, 0x0c, 0xde, 0x4f, 0xbe, 0x3d, 0xdd, 0x89}
};

typedef struct {
    const WCHAR *name;
    ULONG handle;
    LUID luid;
} open_adapter;

extern LONG WINAPI D3DKMTOpenAdapterFromDeviceName(const open_adapter *);
extern LONG WINAPI D3DKMTCloseAdapter(const ULONG *);

typedef struct {
    ULONG problem;
    BOOL has_luid;
    LUID luid;
    const char *ringlog;
    ULONGLONG phase;
    ULONGLONG status;
} snapshot;

static BOOL find_adapter(WCHAR id[MAX_DEVICE_ID_LEN])
{
    HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, NULL, NULL, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) {
        printf("DisplayInventoryError=%lu\n", GetLastError());
        return FALSE;
    }

    unsigned matches = 0;
    for (DWORD i = 0; ; ++i) {
        SP_DEVINFO_DATA info = {.cbSize = sizeof(info)};
        if (!SetupDiEnumDeviceInfo(devices, i, &info)) {
            if (GetLastError() != ERROR_NO_MORE_ITEMS) {
                printf("DisplayInventoryError=%lu\n", GetLastError());
                matches = 0;
            }
            break;
        }
        WCHAR candidate[MAX_DEVICE_ID_LEN], service[128];
        DWORD type;
        if (SetupDiGetDeviceInstanceIdW(devices, &info, candidate, MAX_DEVICE_ID_LEN, NULL) &&
            !_wcsnicmp(candidate, L"PCI\\VEN_10DE&", 13) &&
            SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_SERVICE, &type,
                                              (BYTE *)service, sizeof(service), NULL) &&
            type == REG_SZ && !_wcsicmp(service, L"osvgpu-wddm")) {
            wcscpy(id, candidate);
            ++matches;
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
    printf("MatchingAdapters=%u\n", matches);
    return matches == 1;
}

static ULONG problem_code(WCHAR *id)
{
    DEVINST node;
    ULONG flags, problem;
    if (CM_Locate_DevNodeW(&node, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
        CM_Get_DevNode_Status(&flags, &problem, node, 0) != CR_SUCCESS)
        return UNKNOWN_PROBLEM;
    return (flags & DN_HAS_PROBLEM) ? problem : 0;
}

static BOOL adapter_luid(WCHAR *id, LUID *luid)
{
    ULONG count;
    if (CM_Get_Device_Interface_List_SizeW(&count, &display_interface, id,
                                            CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
        return FALSE;

    WCHAR *paths = calloc(count, sizeof(*paths));
    if (!paths)
        return FALSE;

    BOOL found = FALSE;
    if (CM_Get_Device_Interface_ListW(&display_interface, id, paths, count,
                                      CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS) {
        for (WCHAR *path = paths; *path; path += wcslen(path) + 1) {
            open_adapter args = {.name = path};
            if (D3DKMTOpenAdapterFromDeviceName(&args) == 0) {
                D3DKMTCloseAdapter(&args.handle);
                *luid = args.luid;
                found = luid->LowPart || luid->HighPart;
                if (found)
                    break;
            }
        }
    }
    free(paths);
    return found;
}

static BOOL print_trace(HKEY key, const WCHAR *name, ULONGLONG *number)
{
    BYTE bytes[256];
    DWORD size = sizeof(bytes), type;
    LONG error = RegQueryValueExW(key, name, NULL, &type, bytes, &size);
    printf("%ls=", name);
    if (error == ERROR_FILE_NOT_FOUND) {
        puts("missing");
        return FALSE;
    }
    if (error != ERROR_SUCCESS) {
        printf("error:%ld\n", error);
        return FALSE;
    }

    if ((type == REG_DWORD && size == 4) || (type == REG_QWORD && size == 8)) {
        *number = 0;
        memcpy(number, bytes, size);
        printf("0x%0*llx\n", (int)(size * 2), *number);
        return TRUE;
    }

    for (DWORD i = 0; i < size; ++i)
        printf("%02x", (unsigned)bytes[i]);
    putchar('\n');
    return FALSE;
}

static void dump_traces(snapshot *result)
{
    static const WCHAR *const names[] = {
        L"StartTrace", L"StartPhaseTrace", L"StartTraceAttemptId", L"StartTraceTime100ns",
        L"StartAttemptIdTrace", L"StartAttemptTime100ns",
        L"StopDeviceTime100nsTrace", L"StopDeviceStatusTrace",
        L"RingPrepareAttemptTime100ns", L"RingPrepareStatusTrace", L"RingPreparePathTrace",
        L"RingInheritedDescriptorTrace", L"RingDescriptorBeforeSend", L"RingDescriptorBeforeRecv",
        L"AdapterShutdownResetTrace", L"AdapterPowerTransitionTrace",
        L"ChildShutdownResetTrace", L"ChildPowerTransitionTrace",
        L"AdapterPowerD0Trace", L"ChildPowerD0Trace", L"StopReleasePostDisplayTrace",
        L"CeSetupStageTrace", L"CeWorkTokenTrace", L"CeWorkTokenAttemptsTrace",
        L"CeWorkTokenFirstTrace", L"CeWorkTokenLastTrace", L"RpcFailureTrace"
    };
    HKEY key;
    LONG error = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                              L"SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters",
                              0, KEY_QUERY_VALUE, &key);
    if (error != ERROR_SUCCESS) {
        printf("ParametersError=%ld\n", error);
        return;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        ULONGLONG value;
        if (print_trace(key, names[i], &value)) {
            if (!wcscmp(names[i], L"StartPhaseTrace"))
                result->phase = value;
            if (!wcscmp(names[i], L"RingPrepareStatusTrace"))
                result->status = value;
        }
    }
    for (DWORD i = 0; ; ++i) {
        WCHAR name[256];
        DWORD count = sizeof(name) / sizeof(*name);
        error = RegEnumValueW(key, i, name, &count, NULL, NULL, NULL, NULL);
        if (error == ERROR_NO_MORE_ITEMS)
            break;
        if (error == ERROR_SUCCESS) {
            if (!_wcsnicmp(name, L"Unload", 6) || !_wcsnicmp(name, L"Session", 7) ||
                !_wcsnicmp(name, L"RingAdopt", 9)) {
                ULONGLONG value;
                print_trace(key, name, &value);
            }
        } else if (error != ERROR_MORE_DATA) {
            printf("ParametersEnumError=%ld\n", error);
            break;
        }
    }
    RegCloseKey(key);
}

static DWORD run_child(const WCHAR *program, WCHAR *command)
{
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process;
    fflush(stdout);
    if (!CreateProcessW(program, command, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &process)) {
        printf("ProcessCreateError=%lu\n", GetLastError());
        return (DWORD)-1;
    }

    DWORD exit_code = (DWORD)-1;
    DWORD wait = WaitForSingleObject(process.hProcess, 30000);
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(process.hProcess, &exit_code);
    } else {
        printf("ProcessWaitResult=%lu\n", wait);
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 1000);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return exit_code;
}

static const char *run_ringlog(void)
{
    WCHAR module[PATH_CAP], program[PATH_CAP];
    DWORD length = GetModuleFileNameW(NULL, module, PATH_CAP);
    if (!length || length >= PATH_CAP)
        return "skipped";
    WCHAR *slash = wcsrchr(module, L'\\');
    if (!slash)
        return "skipped";
    *slash = 0;

    static const WCHAR *const candidates[] = {
        L"osvgpu-ringlog.exe", L"..\\wddm\\osvgpu-ringlog.exe", L"..\\package\\osvgpu-ringlog.exe"
    };
    BOOL available = FALSE;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(*candidates); ++i) {
        if (swprintf(program, PATH_CAP, L"%ls\\%ls", module, candidates[i]) < 0)
            continue;
        DWORD attrs = GetFileAttributesW(program);
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            available = TRUE;
            break;
        }
    }
    if (!available)
        return "skipped";

    WCHAR temp[MAX_PATH], output[MAX_PATH], command[PATH_CAP + MAX_PATH + 32];
    length = GetTempPathW(MAX_PATH, temp);
    if (!length || length >= MAX_PATH || !GetTempFileNameW(temp, L"rgl", 0, output)) {
        printf("RinglogTempError=%lu\n", GetLastError());
        return "fail";
    }
    if (!DeleteFileW(output)) {
        printf("RinglogTempError=%lu\n", GetLastError());
        return "fail";
    }
    swprintf(command, sizeof(command) / sizeof(*command), L"\"%ls\" --out \"%ls\"", program, output);
    puts("Child=ringlog");
    DWORD exit_code = run_child(program, command);
    DeleteFileW(output);
    printf("RinglogExit=%lu\n", exit_code);
    return exit_code == 0 ? "ok" : "fail";
}

static void read_adapter(WCHAR *id, snapshot *result)
{
    result->problem = problem_code(id);
    result->has_luid = adapter_luid(id, &result->luid);
}

static void dump_snapshot(snapshot *result)
{
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    printf("CaptureTime100ns=%llu\n", ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime);
    printf("UptimeMs=%llu\n", GetTickCount64());
    if (result->problem == UNKNOWN_PROBLEM)
        puts("ProblemCode=unknown");
    else
        printf("ProblemCode=%lu\n", result->problem);
    if (result->has_luid)
        printf("Luid=%08lx:%08lx\n", (ULONG)result->luid.HighPart, result->luid.LowPart);
    else
        puts("Luid=none");
    result->phase = result->status = 0;
    dump_traces(result);
    result->ringlog = run_ringlog();
    printf("Ringlog=%s\n", result->ringlog);
}

static DWORD device_action(const WCHAR *action, const WCHAR *id)
{
    WCHAR system[MAX_PATH], program[MAX_PATH], command[MAX_PATH + MAX_DEVICE_ID_LEN + 40];
    UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH ||
        swprintf(program, MAX_PATH, L"%ls\\pnputil.exe", system) < 0)
        return (DWORD)-1;
    swprintf(command, sizeof(command) / sizeof(*command), L"\"%ls\" %ls \"%ls\"", program, action, id);
    printf("DeviceAction=%ls\n", action);
    DWORD code = run_child(program, command);
    printf("DeviceActionExit=%lu\n", code);
    return code;
}

int wmain(int argc, WCHAR **argv)
{
    unsigned cycles = 1;
    if ((argc != 2 && argc != 4) ||
        (wcscmp(argv[1], L"--restart") && wcscmp(argv[1], L"--disable-enable")) ||
        (argc == 4 && (wcscmp(argv[2], L"--cycles") || !argv[3][0] ||
                       argv[3][0] < L'1' || argv[3][0] > L'3' || argv[3][1]))) {
        fputs("usage: test_wddm_same_boot_restart.exe (--restart|--disable-enable) [--cycles 1..3]\n", stderr);
        puts("EXIT 2");
        return 2;
    }
    if (argc == 4)
        cycles = (unsigned)(argv[3][0] - L'0');

    WCHAR id[MAX_DEVICE_ID_LEN];
    snapshot result = {.problem = UNKNOWN_PROBLEM, .ringlog = "skipped"};
    BOOL action_ok = FALSE;
    if (find_adapter(id)) {
        printf("InstanceId=%ls\n", id);
        puts("Snapshot=before");
        read_adapter(id, &result);
        dump_snapshot(&result);
        for (unsigned i = 1; i <= cycles && result.problem == 0 && result.has_luid; ++i) {
            printf("Cycle=%u\n", i);
            ULONGLONG start = GetTickCount64();
            if (!wcscmp(argv[1], L"--restart")) {
                action_ok = device_action(L"/restart-device", id) == 0;
            } else {
                action_ok = device_action(L"/disable-device", id) == 0;
                if (action_ok || problem_code(id) == CM_PROB_DISABLED)
                    action_ok = device_action(L"/enable-device", id) == 0 && action_ok;
            }

            /* A failing start can show Code 0 briefly while StartDevice is pending. */
            Sleep(5000);
            ULONGLONG deadline = GetTickCount64() + 25000;
            do {
                read_adapter(id, &result);
                if (result.problem != UNKNOWN_PROBLEM &&
                    (result.problem != 0 || result.has_luid))
                    break;
                Sleep(250);
            } while (GetTickCount64() < deadline);
            printf("ElapsedMs=%llu\n", GetTickCount64() - start);
            puts("Snapshot=after");
            dump_snapshot(&result);
            if (!action_ok)
                break;
        }
    }
    char problem[16] = "unknown";
    if (result.problem != UNKNOWN_PROBLEM)
        snprintf(problem, sizeof(problem), "%lu", result.problem);
    printf("RESULT restart problem=%s luid=%s ringlog=%s stage=%llu status=0x%08lx\n",
           problem, result.has_luid ? "ok" : "none", result.ringlog,
           result.phase >> 32, (ULONG)result.status);
    int exit_code = action_ok && result.problem == 0 && result.has_luid ? 0 : 1;
    printf("EXIT %d\n", exit_code);
    return exit_code;
}
