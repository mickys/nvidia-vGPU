#include <windows.h>
#include <stdio.h>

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

int main(void)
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

    status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, OSVGPU_TRACE_KEY, 0,
                           KEY_QUERY_VALUE, &key);
    if (status != ERROR_SUCCESS) {
        fwprintf(stderr, L"Cannot open HKLM\\%ls (status=%ld)\n",
                 OSVGPU_TRACE_KEY, status);
        return 2;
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
