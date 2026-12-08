/* SPDX-License-Identifier: MIT */
/* Which driver call removes the D3D11 device in Edge's GPU process (card #586).
 *
 * Run against a DDI trace build of the driver. The program makes
 * C:\ProgramData\osvgpu\trace, so that each process writes its own
 * <exe>-<pid>.log, starts Edge with the GPU sandbox off (a sandboxed GPU
 * process cannot open that log), lets it run, ends it, and prints from every
 * msedge log the lines around the first pfnSetErrorCb. It also prints the
 * matching lines of Edge's own chrome_debug.log. It judges nothing: the last
 * line reports what it found. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRACE_DIR "C:\\ProgramData\\osvgpu\\trace"
#define BEFORE 70
#define AFTER 12
#define TAIL 70
#define MAX_REFUSALS 40

static const char *const edge_paths[] = {
    "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
    "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
    "C:\\Edge\\msedge.exe",
};

static char *read_file(const char *path, DWORD *size)
{
    HANDLE file = CreateFileA(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    char *data;
    DWORD got = 0;
    if (file == INVALID_HANDLE_VALUE)
        return NULL;
    *size = GetFileSize(file, NULL);
    data = malloc((size_t)*size + 1);
    if (data == NULL || !ReadFile(file, data, *size, &got, NULL)) {
        CloseHandle(file);
        free(data);
        return NULL;
    }
    CloseHandle(file);
    data[got] = '\0';
    *size = got;
    return data;
}

/* Splits in place; returns the line count. */
static size_t split_lines(char *data, char ***lines_out)
{
    size_t count = 0, capacity = 1024;
    char **lines = malloc(capacity * sizeof(*lines));
    char *line = data;
    while (lines != NULL && line != NULL && *line) {
        char *end = strchr(line, '\n');
        if (end != NULL)
            *end = '\0';
        if (count == capacity) {
            char **grown = realloc(lines, (capacity *= 2) * sizeof(*lines));
            if (grown == NULL)
                break;
            lines = grown;
        }
        {
            size_t length = strlen(line);
            if (length && line[length - 1] == '\r')
                line[length - 1] = '\0';
        }
        lines[count++] = line;
        line = end ? end + 1 : NULL;
    }
    *lines_out = lines;
    return count;
}

static int contains_any(const char *line, const char *const *needles, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (strstr(line, needles[i]) != NULL)
            return 1;
    return 0;
}

static unsigned report_trace(const char *name)
{
    static const char *const refusals[] = {
        "fail", "Fail", "FAIL", "refus", "Refus", "unsupported", "Unsupported", "invalid", "Invalid",
    };
    char path[MAX_PATH];
    char **lines = NULL;
    DWORD size = 0;
    char *data;
    size_t count, first = (size_t)-1;
    unsigned errors = 0, shown = 0;

    _snprintf(path, sizeof(path) - 1, TRACE_DIR "\\%s", name);
    path[sizeof(path) - 1] = '\0';
    data = read_file(path, &size);
    if (data == NULL) {
        printf("TRACE %s unreadable error=%lu\n", name, GetLastError());
        return 0;
    }
    count = split_lines(data, &lines);
    for (size_t i = 0; i < count; ++i)
        if (strstr(lines[i], "SetErrorCb status") != NULL) {
            if (first == (size_t)-1)
                first = i;
            ++errors;
        }
    printf("TRACE %s bytes=%lu lines=%lu seterror=%u\n", name, (unsigned long)size,
        (unsigned long)count, errors);
    for (size_t i = 0; i < count; ++i)
        if (strstr(lines[i], "SetErrorCb") != NULL)
            printf("  SETERROR line=%lu %s\n", (unsigned long)(i + 1), lines[i]);
    if (first != (size_t)-1) {
        const size_t from = first > BEFORE ? first - BEFORE : 0;
        const size_t to = first + AFTER < count ? first + AFTER : count;
        printf("  CONTEXT lines %lu..%lu around the first SetErrorCb\n",
            (unsigned long)(from + 1), (unsigned long)to);
        for (size_t i = from; i < to; ++i)
            printf("  %c%5lu %s\n", i == first ? '>' : ' ', (unsigned long)(i + 1), lines[i]);
    }
    for (size_t i = 0; i < count && shown < MAX_REFUSALS; ++i)
        if (contains_any(lines[i], refusals, ARRAYSIZE(refusals))) {
            printf("  REFUSAL line=%lu %s\n", (unsigned long)(i + 1), lines[i]);
            ++shown;
        }
    printf("  TAIL\n");
    for (size_t i = count > TAIL ? count - TAIL : 0; i < count; ++i)
        printf("   %5lu %s\n", (unsigned long)(i + 1), lines[i]);
    free(lines);
    free(data);
    return errors;
}

static unsigned report_edge_log(const char *profile, unsigned *crashes)
{
    static const char *const wanted[] = {
        "DComposition", "was removed", "0x887A", "exit_code", "Context was lost",
        "crashed", "FATAL", "Reinitialized the GPU", "gpu_init", "angle_platform_impl",
    };
    char path[MAX_PATH];
    char **lines = NULL;
    DWORD size = 0;
    char *data;
    size_t count;
    unsigned removed = 0, shown = 0;

    _snprintf(path, sizeof(path) - 1, "%s\\chrome_debug.log", profile);
    path[sizeof(path) - 1] = '\0';
    data = read_file(path, &size);
    if (data == NULL) {
        printf("EDGELOG unreadable error=%lu\n", GetLastError());
        return 0;
    }
    count = split_lines(data, &lines);
    printf("EDGELOG bytes=%lu lines=%lu\n", (unsigned long)size, (unsigned long)count);
    for (size_t i = 0; i < count; ++i) {
        if (strstr(lines[i], "DCompositionCreateDevice3 failed") != NULL)
            ++removed;
        if (strstr(lines[i], "GPU process exited unexpectedly") != NULL)
            ++*crashes;
        if (shown < 160 && (contains_any(lines[i], wanted, ARRAYSIZE(wanted)) ||
                strstr(lines[i], ":ERROR:") != NULL || strstr(lines[i], ":WARNING:") != NULL)) {
            const int fatal = strstr(lines[i], "FATAL") != NULL;
            printf("  EDGE %lu %.400s\n", (unsigned long)(i + 1), lines[i]);
            ++shown;
            /* A fatal message continues on the lines below it. */
            for (size_t j = i + 1; fatal && j < count && j < i + 16; ++j)
                printf("  EDGE+ %lu %.300s\n", (unsigned long)(j + 1), lines[j]);
        }
    }
    free(lines);
    free(data);
    return removed;
}

int main(int argc, char **argv)
{
    char temp[MAX_PATH], profile[MAX_PATH], command[2048];
    const char *edge = NULL;
    const int sandbox = argc > 1 && strcmp(argv[1], "--sandbox") == 0;
    const DWORD seconds = 18;
    STARTUPINFOA startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process = {0};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    WIN32_FIND_DATAA found;
    HANDLE job, find;
    unsigned logs = 0, errors = 0, removed, crashes = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    (void)CreateDirectoryA("C:\\ProgramData\\osvgpu", NULL);
    if (!CreateDirectoryA(TRACE_DIR, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        printf("RESULT edge-gpu-ddi-trace SETUP-FAILED trace-dir error=%lu\n", GetLastError());
        return 2;
    }
    for (size_t i = 0; i < ARRAYSIZE(edge_paths); ++i)
        if (GetFileAttributesA(edge_paths[i]) != INVALID_FILE_ATTRIBUTES) {
            edge = edge_paths[i];
            break;
        }
    if (edge == NULL) {
        printf("RESULT edge-gpu-ddi-trace SETUP-FAILED no-edge\n");
        return 2;
    }
    if (!GetTempPathA(sizeof(temp), temp))
        strcpy(temp, "C:\\Windows\\Temp\\");
    _snprintf(profile, sizeof(profile) - 1, "%sosvgpu-586-edge-%lu", temp,
        (unsigned long)GetCurrentProcessId());
    profile[sizeof(profile) - 1] = '\0';
    _snprintf(command, sizeof(command) - 1,
        "\"%s\" --user-data-dir=\"%s\" --no-first-run --no-default-browser-check %s"
        "--enable-logging --v=0 --window-position=0,0 --window-size=640,420 "
        "--app=\"data:text/html,<canvas id=c width=160 height=120></canvas><script>"
        "var g=document.getElementById('c').getContext('webgl');"
        "function f(){g.clearColor(0,1,0,1);g.clear(16384);requestAnimationFrame(f)}f()</script>\"",
        edge, profile, sandbox ? "" : "--disable-gpu-sandbox ");
    command[sizeof(command) - 1] = '\0';
    printf("EDGE %s sandbox=%d profile=%s\n", edge, sandbox, profile);

    job = CreateJobObjectA(NULL, NULL);
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job == NULL ||
        !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        printf("RESULT edge-gpu-ddi-trace SETUP-FAILED job error=%lu\n", GetLastError());
        return 2;
    }
    if (!CreateProcessA(NULL, command, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL,
            &startup, &process)) {
        printf("RESULT edge-gpu-ddi-trace SETUP-FAILED launch error=%lu\n", GetLastError());
        return 2;
    }
    if (!AssignProcessToJobObject(job, process.hProcess))
        printf("EDGE job assignment error=%lu\n", GetLastError());
    ResumeThread(process.hThread);
    for (DWORD i = 0; i < seconds; ++i)
        Sleep(1000);
    TerminateJobObject(job, 0);
    TerminateProcess(process.hProcess, 0);
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(job);
    Sleep(500);

    find = FindFirstFileA(TRACE_DIR "\\msedge.exe-*.log", &found);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            char path[MAX_PATH];
            ++logs;
            errors += report_trace(found.cFileName);
            _snprintf(path, sizeof(path) - 1, TRACE_DIR "\\%s", found.cFileName);
            path[sizeof(path) - 1] = '\0';
            (void)DeleteFileA(path);
        } while (FindNextFileA(find, &found));
        FindClose(find);
    }
    removed = report_edge_log(profile, &crashes);
    /* Other processes go back to the single shared log. */
    (void)RemoveDirectoryA(TRACE_DIR);
    printf("RESULT edge-gpu-ddi-trace DONE sandbox=%d logs=%u seterror=%u dcomp_removed=%u gpu_crashes=%u\n",
        sandbox, logs, errors, removed, crashes);
    printf("EXIT 0\n");
    return 0;
}
