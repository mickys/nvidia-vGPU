// SPDX-License-Identifier: MIT

#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <dxgi.h>
#include <vulkan/vulkan.h>
#include <cstdio>
#include "../src/um/osvgpu_vulkan_wddm.hpp"

#if __has_include("../src/um/vulkan/adapter_identity.inc")
#include "../src/um/vulkan/adapter_identity.inc"
#else
static bool query_adapter_uuid(const osvgpu_wddm_calls &, LUID, uint8_t *) { return false; }
#endif

static unsigned opened;
static unsigned queried;
static unsigned closed;
static const wchar_t *guid = L"{AABBCCDD-0011-2233-4455-66778899AaBb}";

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *adapter)
{
    if (adapter->AdapterLuid.LowPart != 12 || adapter->AdapterLuid.HighPart != -9)
        return STATUS_INVALID_PARAMETER;
    ++opened;
    const_cast<D3DKMT_OPENADAPTERFROMLUID *>(adapter)->hAdapter = 7;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *query)
{
    if (query->Type != KMTQAITYPE_QUERY_ADAPTER_UNIQUE_GUID ||
        query->hAdapter != 7 || query->PrivateDriverDataSize != sizeof(D3DKMT_QUERY_ADAPTER_UNIQUE_GUID))
        return STATUS_INVALID_PARAMETER;
    ++queried;
    auto *result = static_cast<D3DKMT_QUERY_ADAPTER_UNIQUE_GUID *>(query->pPrivateDriverData);
    if (!guid) return STATUS_NOT_SUPPORTED;
    std::wcscpy(result->AdapterUniqueGUID, guid);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *close)
{
    if (close->hAdapter != 7) return STATUS_INVALID_PARAMETER;
    ++closed;
    return STATUS_SUCCESS;
}

int main()
{
    osvgpu_wddm_calls calls{};
    calls.open_adapter = open_adapter;
    calls.query_adapter = query_adapter;
    calls.close_adapter = close_adapter;
    const LUID luid{12, -9};
    uint8_t uuid[VK_UUID_SIZE]{};
    const uint8_t expected[VK_UUID_SIZE] = {
        0xaa, 0xbb, 0xcc, 0xdd, 0x00, 0x11, 0x22, 0x33,
        0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb,
    };
    if (!query_adapter_uuid(calls, luid, uuid) || std::memcmp(uuid, expected, sizeof(uuid))) {
        std::puts("Adapter GUID did not produce the expected device UUID");
        return 1;
    }
    const wchar_t *invalid[] = {
        L"{00000000-0000-0000-0000-000000000000}",
        L"{aabbccdg-0011-2233-4455-66778899aabb}",
        L"{aabbccdd_0011-2233-4455-66778899aabb}",
        L"{aabbccdd-0011-2233-4455-66778899aabb}x",
        nullptr,
    };
    for (const auto *value : invalid) {
        guid = value;
        if (query_adapter_uuid(calls, luid, uuid) || std::memcmp(uuid, expected, sizeof(uuid)))
            return 2;
    }
    if (query_adapter_uuid(calls, LUID{}, uuid) || opened != 6 || queried != 6 || closed != 6)
        return 3;
    std::puts("Adapter identity callback fixture passed");
}
