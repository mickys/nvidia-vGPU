// SPDX-License-Identifier: MIT
#pragma once
#include <d3d10_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include "native_harness/harness.h"

using Microsoft::WRL::ComPtr;

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, (unsigned long)hr);
        throw hr;
    }
}

static ComPtr<IDXGIAdapter> find_adapter()
{
    ComPtr<IDXGIFactory> factory;
    check(CreateDXGIFactory(IID_PPV_ARGS(factory.GetAddressOf())), "CreateDXGIFactory");
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter> adapter;
        check(factory->EnumAdapters(i, &adapter), "EnumAdapters for OSVGPU");
        DXGI_ADAPTER_DESC desc;
        check(adapter->GetDesc(&desc), "GetDesc");
        if (probe_adapter_matches(PROBE_OURS, desc.Description, desc.VendorId, desc.DeviceId, false))
            return adapter;
    }
}

static inline ComPtr<ID3D10Device1> create_device(D3D10_FEATURE_LEVEL1 level)
{
    auto adapter = find_adapter();
    ComPtr<ID3D10Device1> device;
    HMODULE runtime = LoadLibraryExW(L"d3d10_1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!runtime) check(HRESULT_FROM_WIN32(GetLastError()), "Load d3d10_1.dll");
    FARPROC symbol = GetProcAddress(runtime, "D3D10CreateDevice1");
    if (!symbol) check(HRESULT_FROM_WIN32(GetLastError()), "Find D3D10CreateDevice1");
    decltype(&D3D10CreateDevice1) create;
    static_assert(sizeof(create) == sizeof(symbol));
    std::memcpy(&create, &symbol, sizeof(create));
    check(create(adapter.Get(), D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
          level, D3D10_1_SDK_VERSION, &device), "D3D10CreateDevice1");

    return device;
}
