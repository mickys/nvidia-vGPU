#include <windows.h>
#include <stdio.h>
#include <string.h>

#define OSVGPU_TRACE_KEY \
    L"SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters"

typedef struct osvgpu_trace_value {
    const wchar_t *name;
    ULONGLONG value;
} osvgpu_trace_value;

static BOOL osvgpu_read_qword(HKEY key, const wchar_t *name,
                              ULONGLONG *value)
{
    DWORD type = 0;
    DWORD size = sizeof(*value);
    LONG status = RegQueryValueExW(key, name, NULL, &type,
                                   (LPBYTE)value, &size);

    if (status != ERROR_SUCCESS || type != REG_QWORD ||
        size != sizeof(*value)) {
        fwprintf(stderr, L"%ls: registry read failed (status=%ld type=%lu size=%lu)\n",
                 name, status, type, size);
        return FALSE;
    }
    wprintf(L"%ls=0x%016llX\n", name, (unsigned long long)*value);
    return TRUE;
}

static int osvgpu_report_ring_startup(HKEY key)
{
    static const wchar_t *const details[] = {
        L"RingPrepareAttemptTime100ns",
        L"RingPreparePathTrace",
        L"RingDescriptorBeforeSend",
        L"RingDescriptorBeforeRecv",
        L"RingAllocSendStatusTrace",
        L"RingAllocRecvStatusTrace",
    };
    ULONGLONG value = 0, inherited = 0, prepare = 0;
    BOOL complete = TRUE;

    for (SIZE_T i = 0; i < sizeof(details) / sizeof(details[0]); ++i)
        if (!osvgpu_read_qword(key, details[i], &value))
            complete = FALSE;
    if (!osvgpu_read_qword(key, L"RingInheritedDescriptorTrace", &inherited))
        complete = FALSE;
    if (!osvgpu_read_qword(key, L"RingPrepareStatusTrace", &prepare))
        complete = FALSE;
    if (!complete)
        return 2;
    if (inherited)
        fwprintf(stderr, L"Ring preparation rejected inherited descriptors.\n");
    return inherited || prepare ? 1 : 0;
}

int main(int argc, char **argv)
{
    static const osvgpu_trace_value required[] = {
        {L"StartTrace", 0},
        {L"GpuCopySemaphoreTrace", 0x53515542ull},
        {L"GpuCopyStatusTrace", 0}
    };
    HKEY key = NULL;
    SIZE_T index;
    BOOL passed = TRUE;
    LONG status;

    const BOOL ring_startup = argc == 2 && strcmp(argv[1], "--ring-startup") == 0;
    if (argc != 1 && !ring_startup) {
        fwprintf(stderr, L"Usage: osvgpu-wddm-status.exe [--ring-startup]\n");
        return 2;
    }

    status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, OSVGPU_TRACE_KEY, 0,
                           KEY_QUERY_VALUE, &key);
    if (status != ERROR_SUCCESS) {
        fwprintf(stderr, L"Cannot open HKLM\\%ls (status=%ld)\n",
                 OSVGPU_TRACE_KEY, status);
        return 2;
    }

    if (ring_startup) {
        const int result = osvgpu_report_ring_startup(key);
        RegCloseKey(key);
        return result;
    }

    for (index = 0; index < sizeof(required) / sizeof(required[0]); ++index) {
        ULONGLONG actual = 0;

        if (!osvgpu_read_qword(key, required[index].name, &actual)) {
            passed = FALSE;
            continue;
        }
        if (actual != required[index].value) {
            fwprintf(stderr, L"%ls: expected 0x%016llX\n",
                     required[index].name,
                     (unsigned long long)required[index].value);
            passed = FALSE;
        }
    }
    {
        ULONGLONG expected0 = 0, expected1 = 0;
        ULONGLONG actual0 = 0, actual1 = 0;
        BOOL have_values =
            osvgpu_read_qword(key, L"GpuCopyExpected0Trace", &expected0) &&
            osvgpu_read_qword(key, L"GpuCopyExpected1Trace", &expected1) &&
            osvgpu_read_qword(key, L"GpuCopyReadback0Trace", &actual0) &&
            osvgpu_read_qword(key, L"GpuCopyReadback1Trace", &actual1);
        if (!have_values || expected0 != actual0 || expected1 != actual1) {
            fwprintf(stderr, L"GPU copy expected/readback values differ.\n");
            passed = FALSE;
        }
    }

    RegCloseKey(key);
    if (!passed) {
        fwprintf(stderr, L"GPU copy verification failed.\n");
        return 1;
    }
    wprintf(L"GPU COPY0 completion and CPU readback verified.\n");
    return 0;
}
