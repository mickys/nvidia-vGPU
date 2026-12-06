// SPDX-License-Identifier: MIT
#ifndef ROUNDS_NATIVE_D3D_H
#define ROUNDS_NATIVE_D3D_H

#include "harness.h"

#include <windows.h>
#include <d3d9.h>
#include <d3d10.h>
#include <d3d11.h>
#include <d3d12.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns -1 for normal invocations, otherwise the identity-only process exit code.
int probe_reference_identity(int argc, char **argv);

// For probes that need the ordinal before creation, or create a D3D9Ex device.
HRESULT probe_d3d9_select(IDirect3D9 *runtime, enum probe_adapter kind, UINT *ordinal);
bool probe_d3d9_verify(IDirect3DDevice9 *device, enum probe_adapter kind, UINT ordinal);

// Successful creation transfers the returned COM reference(s) to the caller.
HRESULT probe_d3d9_create(IDirect3D9 *runtime, enum probe_adapter kind, HWND focus,
                          DWORD behavior, const D3DPRESENT_PARAMETERS *present,
                          IDirect3DDevice9 **device);
HRESULT probe_d3d10_create(enum probe_adapter kind, UINT flags, ID3D10Device **device);
HRESULT probe_d3d11_create(enum probe_adapter kind, UINT flags,
                           const D3D_FEATURE_LEVEL *levels, UINT level_count,
                           ID3D11Device **device, ID3D11DeviceContext **context);
// If supplied, setup_failed distinguishes adapter selection from device checks.
HRESULT probe_d3d12_create(enum probe_adapter kind, D3D_FEATURE_LEVEL minimum,
                           ID3D12Device **device, bool *setup_failed);

// Stop submission before draining, and drain before releasing work resources.
// A failed drain leaves work outstanding. End the probe without explicitly
// releasing resources still in use. D3D11 requires the immediate context.
// For D3D12, drain every submitting queue. The caller retains the fence and
// reserves a value greater than any other signal on it, with no competing signals.
HRESULT probe_d3d9_drain(IDirect3DDevice9 *device, DWORD timeout_ms);
HRESULT probe_d3d10_drain(ID3D10Device *device, DWORD timeout_ms);
HRESULT probe_d3d11_drain(ID3D11Device *device, ID3D11DeviceContext *context,
                          DWORD timeout_ms);
HRESULT probe_d3d12_drain(ID3D12CommandQueue *queue, ID3D12Fence *fence,
                          UINT64 value, DWORD timeout_ms);

#ifdef __cplusplus
}
#endif
#endif
