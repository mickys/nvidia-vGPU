// SPDX-License-Identifier: MIT
#ifndef OSVGPU_D3D9_PROBE_HPP
#define OSVGPU_D3D9_PROBE_HPP

#include "native_harness/d3d.h"

#include <cstring>

struct D3D9Options {
    probe_options common = {};
    enum probe_adapter legacy_reference = PROBE_OURS;

    bool parse(int argc, char **argv, probe_parse_arg specific, void *data)
    {
        if (!probe_parse(argc, argv, specific, data, &common))
            return false;
        if (legacy_reference == PROBE_OURS)
            return true;
        if (common.adapter != PROBE_OURS)
            return false;
        common.adapter = legacy_reference;
        return true;
    }

    int alias(const char *arg, const char *name, enum probe_adapter kind)
    {
        if (legacy_reference != PROBE_OURS || strcmp(arg, name))
            return 0;
        legacy_reference = kind;
        return 1;
    }
};

inline int d3d9_setup_failure(const char *label)
{
    probe_result(stdout, label, false);
    return probe_finish(stdout, 2);
}

inline int d3d9_verdict(const char *label, bool passed)
{
    probe_result(stdout, label, passed);
    return probe_finish(stdout, passed ? 0 : 1);
}

inline bool d3d9_drain(IDirect3DDevice9 *device)
{
    const HRESULT status = probe_d3d9_drain(device, 5000);
    if (FAILED(status))
        fprintf(stderr, "D3D9 event drain failed: 0x%08lx\n", static_cast<unsigned long>(status));
    return SUCCEEDED(status);
}

inline HRESULT d3d9_create(IDirect3D9 *runtime, enum probe_adapter kind,
                           const D3DPRESENT_PARAMETERS &pp, IDirect3DDevice9 **device)
{
    if (!runtime || !pp.hDeviceWindow)
        return D3DERR_NOTAVAILABLE;
    const HRESULT status = probe_d3d9_create(runtime, kind, pp.hDeviceWindow,
        D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, device);
    if (FAILED(status))
        fprintf(stderr, "D3D9 HAL setup failed: 0x%08lx\n", static_cast<unsigned long>(status));
    return status;
}

#endif
