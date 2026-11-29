// SPDX-License-Identifier: MIT
#include <cstdio>
#include <cstdlib>

// Process-local, one-shot transport fault. A packet ordinal is assigned at
// the application packet's Render boundary. Discovery probes use a different
// helper and cannot consume the injection.
struct osvgpu_idle_trial_packet {
    enum class phase { none, render, signal, wait };
    struct configuration {
        phase point;
        unsigned long ordinal;
    };

    static configuration configure()
    {
        char value[48];
        const DWORD length = GetEnvironmentVariableA("OSVGPU_IDLE_TRIAL_FAULT", value,
            sizeof(value));
        if (!length || length >= sizeof(value)) return {};
        const char *number;
        phase point;
        if (!std::strncmp(value, "render:", 7)) {
            point = phase::render;
            number = value + 7;
        } else if (!std::strncmp(value, "signal:", 7)) {
            point = phase::signal;
            number = value + 7;
        } else if (!std::strncmp(value, "wait:", 5)) {
            point = phase::wait;
            number = value + 5;
        } else return {};
        const size_t digits = std::strspn(number, "0123456789");
        if (!digits || digits > 9 || number[digits]) return {};
        return {point, std::strtoul(number, nullptr, 10)};
    }

    static LONG next_ordinal()
    {
        static volatile LONG count;
        return InterlockedIncrement(&count);
    }

    const configuration config = configure();
    const LONG ordinal = config.ordinal ? next_ordinal() : 0;

    bool selected(phase point) const
    {
        return ordinal > 0 && static_cast<unsigned long>(ordinal) == config.ordinal &&
            config.point == point;
    }

    void trace(const char *stage) const
    {
        if (!ordinal) return;
        std::fprintf(stderr, "IDLE_TRIAL packet=%ld stage=%s\n", ordinal, stage);
        std::fflush(stderr);
    }

    NTSTATUS render(const osvgpu_wddm_calls &calls, D3DKMT_RENDER &request) const
    {
        trace("attempt");
        if (selected(phase::render)) {
            trace("injected-render");
            return STATUS_UNSUCCESSFUL;
        }
        trace("backend-render");
        return calls.render(&request);
    }

    NTSTATUS signal(const osvgpu_wddm_calls &calls,
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 &request, HANDLE event) const
    {
        trace("backend-signal");
        const NTSTATUS result = calls.signal(&request);
        if (result != STATUS_SUCCESS || !selected(phase::signal)) return result;
        // Retire the real packet before substituting a failure at this boundary.
        trace("drain-wait");
        if (WaitForSingleObject(event, 2000) != WAIT_OBJECT_0) return STATUS_IO_TIMEOUT;
        trace("injected-signal");
        return STATUS_UNSUCCESSFUL;
    }

    DWORD wait(HANDLE event) const
    {
        trace("backend-wait");
        const DWORD result = WaitForSingleObject(event, 2000);
        if (result != WAIT_OBJECT_0 || !selected(phase::wait)) return result;
        trace("injected-wait");
        return WAIT_TIMEOUT;
    }
};
