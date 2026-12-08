#ifndef DESKTOP_ACQUISITION_H
#define DESKTOP_ACQUISITION_H

#include <windows.h>
#include <tlhelp32.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static inline unsigned long long file_ticks(FILETIME time)
{
    return ((unsigned long long)time.dwHighDateTime << 32) | time.dwLowDateTime;
}

static inline unsigned long long utc_ms(void)
{
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    return file_ticks(now) / 10000 - 11644473600000ULL;
}

static inline void json_string(const wchar_t *value)
{
    putchar('"');
    for (; *value; ++value) {
        unsigned ch = *value;
        if (ch == '"' || ch == '\\')
            printf("\\%c", ch);
        else if (ch < 32 || ch >= 127)
            printf("\\u%04x", ch);
        else
            putchar(ch);
    }
    putchar('"');
}

static inline bool image_is(const PROCESSENTRY32W *process, const wchar_t *image)
{
    return _wcsicmp(process->szExeFile, image) == 0;
}

static inline bool positive_arg(const wchar_t *arg, unsigned limit, unsigned *out)
{
    for (const wchar_t *ch = arg; *ch; ++ch) {
        if (*ch < L'0' || *ch > L'9')
            return false;
    }
    unsigned long number = wcstoul(arg, NULL, 10);
    if (!number || number > limit)
        return false;
    *out = (unsigned)number;
    return true;
}

#endif
