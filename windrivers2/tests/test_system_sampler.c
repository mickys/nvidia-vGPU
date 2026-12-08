#include "desktop_acquisition.h"
#include <pdh.h>
#include <pdhmsg.h>

struct process {
    DWORD pid;
    wchar_t image[MAX_PATH];
    unsigned long long birth;
    unsigned long long cpu;
    unsigned long long delta;
};

static int compare_pid(const void *left, const void *right)
{
    DWORD a = ((const struct process *)left)->pid, b = ((const struct process *)right)->pid;
    return (a > b) - (a < b);
}

static int compare_image(const void *left, const void *right)
{
    return _wcsicmp(((const struct process *)left)->image, ((const struct process *)right)->image);
}

static int compare_cpu(const void *left, const void *right)
{
    const struct process *a = left, *b = right;
    return a->delta == b->delta ? compare_image(a, b) : a->delta < b->delta ? 1 : -1;
}

static struct process *snapshot(size_t *count)
{
    *count = 0;
    HANDLE handle = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (handle == INVALID_HANDLE_VALUE)
        return NULL;
    size_t capacity = 128;
    struct process *items = malloc(capacity * sizeof(*items));
    PROCESSENTRY32W entry = {.dwSize = sizeof(entry)};
    if (!items || !Process32FirstW(handle, &entry))
        goto fail;

    do {
        if (!entry.th32ProcessID)
            continue;
        if (*count == capacity) {
            capacity *= 2;
            struct process *grown = realloc(items, capacity * sizeof(*items));
            if (!grown)
                goto fail;
            items = grown;
        }
        struct process *item = &items[(*count)++];
        *item = (struct process){.pid = entry.th32ProcessID};
        wcscpy(item->image, entry.szExeFile);
        wchar_t *extension = wcsrchr(item->image, L'.');
        if (extension && !_wcsicmp(extension, L".exe"))
            *extension = 0;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, item->pid);
        if (process) {
            FILETIME birth, exit, kernel, user;
            if (GetProcessTimes(process, &birth, &exit, &kernel, &user)) {
                item->birth = file_ticks(birth);
                item->cpu = file_ticks(kernel) + file_ticks(user);
            }
            CloseHandle(process);
        }
    } while (Process32NextW(handle, &entry));

    if (GetLastError() != ERROR_NO_MORE_FILES)
        goto fail;
    CloseHandle(handle);
    qsort(items, *count, sizeof(*items), compare_pid);
    return items;

fail:
    CloseHandle(handle);
    free(items);
    return NULL;
}

static void counter(PDH_HCOUNTER handle, bool disk_idle, double divisor, unsigned precision)
{
    PDH_FMT_COUNTERVALUE value;
    if (!handle || PdhGetFormattedCounterValue(handle, PDH_FMT_DOUBLE, NULL, &value) != ERROR_SUCCESS ||
        (value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA)) {
        printf("null");
        return;
    }
    double observed = disk_idle ? 100 - value.doubleValue : value.doubleValue;
    printf("%.*f", (int)precision, (observed >= 0 ? observed : 0) / divisor);
}

static bool sample(const PDH_HCOUNTER counters[3], unsigned long long interval, struct process *current,
                   size_t count, const struct process *previous, size_t previous_count)
{
    struct process *totals = malloc(count * sizeof(*totals));
    if (!totals)
        return false;
    printf("{\"utc\":%llu,\"interval_ms\":%llu,\"cpu_percent\":", utc_ms(), interval);
    counter(counters[0], false, 1, 1);
    printf(",\"disk_busy_percent\":");
    counter(counters[1], true, 1, 1);
    printf(",\"disk_mb_per_s\":");
    counter(counters[2], false, 1048576, 2);
    printf(",\"dwm_pids\":[");

    const char *separator = "";
    for (size_t i = 0; i < count; ++i) {
        struct process *item = &current[i];
        if (!_wcsicmp(item->image, L"dwm")) {
            printf("%s%lu", separator, item->pid);
            separator = ",";
        }
        const struct process *old = previous ? bsearch(item, previous, previous_count, sizeof(*previous), compare_pid) : NULL;
        if (previous && item->birth && (!old || old->birth != item->birth))
            item->delta = item->cpu;
        if (old && item->birth && item->birth == old->birth && item->cpu >= old->cpu)
            item->delta = item->cpu - old->cpu;
        totals[i] = *item;
    }

    qsort(totals, count, sizeof(*totals), compare_image);
    size_t names = 0;
    for (size_t i = 0; i < count; ++i) {
        if (names && !compare_image(&totals[names - 1], &totals[i]))
            totals[names - 1].delta += totals[i].delta;
        else
            totals[names++] = totals[i];
    }
    unsigned long long dwm = 0, explorer = 0;
    for (size_t i = 0; i < names; ++i) {
        if (!_wcsicmp(totals[i].image, L"dwm"))
            dwm = totals[i].delta;
        if (!_wcsicmp(totals[i].image, L"explorer"))
            explorer = totals[i].delta;
    }
    qsort(totals, names, sizeof(*totals), compare_cpu);
    printf("],\"dwm_ms\":%llu,\"explorer_ms\":%llu,\"top_ms\":{", dwm / 10000, explorer / 10000);
    for (size_t i = 0; i < names && i < 8 && totals[i].delta / 10000; ++i) {
        if (i)
            putchar(',');
        json_string(totals[i].image);
        printf(":%llu", totals[i].delta / 10000);
    }
    puts("}}");
    free(totals);
    return true;
}

int wmain(int argc, wchar_t **argv)
{
    unsigned seconds, interval;
    if (argc != 3 || !positive_arg(argv[1], 200, &seconds) || !positive_arg(argv[2], 10000, &interval) ||
        interval < 100 || interval > seconds * 1000)
        return 2;

    const wchar_t *paths[] = {L"\\Processor(_Total)\\% Processor Time",
                              L"\\PhysicalDisk(_Total)\\% Idle Time",
                              L"\\PhysicalDisk(_Total)\\Disk Bytes/sec"};
    PDH_HQUERY query = NULL;
    PDH_HCOUNTER counters[3] = {NULL};
    if (PdhOpenQueryW(NULL, 0, &query) == ERROR_SUCCESS) {
        for (size_t i = 0; i < 3; ++i) {
            if (PdhAddEnglishCounterW(query, paths[i], 0, &counters[i]) != ERROR_SUCCESS)
                counters[i] = NULL;
        }
        PdhCollectQueryData(query);
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    struct process *previous = NULL;
    size_t previous_count = 0;
    ULONGLONG start = GetTickCount64(), last = start, now = start;
    int result = 0;
    do {
        Sleep(interval);
        if (query)
            PdhCollectQueryData(query);
        size_t count;
        struct process *current = snapshot(&count);
        now = GetTickCount64();
        if (!current || !sample(counters, now - last, current, count, previous, previous_count))
            result = 1;
        free(previous);
        previous = current;
        previous_count = count;
        last = now;
        fflush(stdout);
    } while (!result && now - start < seconds * 1000);
    free(previous);
    if (query)
        PdhCloseQuery(query);
    return result;
}
