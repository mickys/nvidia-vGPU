#pragma once

#include <windows.h>
#include <stdio.h>

class osvgpu_test_phase_log {
    HANDLE file = INVALID_HANDLE_VALUE;
    LARGE_INTEGER frequency = {};
    bool failed = false;

public:
    osvgpu_test_phase_log() = default;
    osvgpu_test_phase_log(const osvgpu_test_phase_log &) = delete;
    osvgpu_test_phase_log &operator=(const osvgpu_test_phase_log &) = delete;

    ~osvgpu_test_phase_log()
    {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }

    bool open(const char *path)
    {
        if (!path) return true;
        // A reused path could make stale evidence look like the current run.
        if (QueryPerformanceFrequency(&frequency))
            file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) return true;
        fprintf(stderr, "Cannot create phase log: %s\n", path);
        return false;
    }

    bool record(unsigned frame, const char *phase, const char *edge, HRESULT status = S_OK)
    {
        if (failed) return false;
        if (file == INVALID_HANDLE_VALUE) return true;
        LARGE_INTEGER now;
        if (QueryPerformanceCounter(&now)) {
            char line[256];
            const int length = snprintf(line, sizeof(line),
                "qpc=%lld qpc_hz=%lld pid=%lu tid=%lu frame=%u phase=%s edge=%s hr=0x%08lx\n",
                now.QuadPart, frequency.QuadPart, GetCurrentProcessId(), GetCurrentThreadId(),
                frame, phase, edge, static_cast<unsigned long>(status));
            DWORD written;
            if (length > 0 && static_cast<size_t>(length) < sizeof(line) &&
                WriteFile(file, line, static_cast<DWORD>(length), &written, nullptr) &&
                written == static_cast<DWORD>(length) && FlushFileBuffers(file))
                return true;
        }
        failed = true;
        fprintf(stderr, "Phase log write failed at frame %u %s %s\n", frame, phase, edge);
        return false;
    }
};
