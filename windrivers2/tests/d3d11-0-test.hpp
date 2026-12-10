// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <cstring>

static bool select_11_0()
{
    return SetEnvironmentVariableW(L"OSVGPU_TEST_DDI_11_0", L"1") != FALSE;
}

static bool using_11_0()
{
    HMODULE module = GetModuleHandleW(L"osvgpu-wddm-umd.dll");
    FARPROC symbol = module ? GetProcAddress(module, "OsvgpuLastCreatedDDI") : nullptr;
    UINT (WINAPI *query)();
    std::memcpy(&query, &symbol, sizeof(query));
    if (!query) return false;
    const UINT version = query();
    return version == 0xb000a || version == 0xb000b;
}
