// SPDX-License-Identifier: MIT
#ifndef D3D11_RESOURCE_PROBE_HPP
#define D3D11_RESOURCE_PROBE_HPP

#include "native_harness/d3d.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

inline int resource_result(const char *label, int status)
{
    probe_result(stdout, label, status == 0);
    return probe_finish(stdout, status);
}

template<class Parse>
bool resource_parse(int argc, char **argv, probe_options &options, Parse parse)
{
    return probe_parse(argc, argv, [](int count, char *const *args, void *data) {
        return (*static_cast<Parse *>(data))(count, args);
    }, &parse, &options);
}

inline bool resource_uint(const char *text, unsigned &value)
{
    if (*text < '0' || *text > '9') return false;
    char *end;
    errno = 0;
    const unsigned long parsed = std::strtoul(text, &end, 10);
    if (*end || errno == ERANGE || parsed > std::numeric_limits<unsigned>::max()) return false;
    value = static_cast<unsigned>(parsed);
    return true;
}

inline bool resource_flag(const char *argument, const char *name, bool &value)
{
    if (std::strcmp(argument, name) || value) return false;
    value = true;
    return true;
}

inline bool resource_adapter(probe_options &options, bool warp)
{
    if (warp && options.adapter != PROBE_OURS) return false;
    if (warp) options.adapter = PROBE_WARP;
    return true;
}

inline bool resource_wine_reference(probe_adapter adapter)
{
    return adapter != PROBE_OURS &&
        probe_running_under_wine();
}

inline void resource_check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s: 0x%08lx\n", operation, static_cast<unsigned long>(hr));
        std::exit(resource_result(operation, 2));
    }
}

// Keep the probes' preallocated event query for timed workloads.
inline HRESULT resource_wait_event(ID3D11DeviceContext *context, ID3D11Query *query)
{
    context->End(query);
    context->Flush();
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        BOOL done = FALSE;
        const HRESULT hr = context->GetData(query, &done, sizeof(done), 0);
        if (FAILED(hr) || (hr == S_OK && done)) return hr;
        if (GetTickCount64() - start >= 5000) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        Sleep(0);
    }
}

#endif
