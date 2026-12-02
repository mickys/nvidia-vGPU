// SPDX-License-Identifier: MIT
#define WIN32_LEAN_AND_MEAN
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <d3dkmthk.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "osvgpu/escape.h"
#include "osvgpu/wire.h"

typedef NTSTATUS (APIENTRY *open_fn)(D3DKMT_OPENADAPTERFROMLUID *);
typedef NTSTATUS (APIENTRY *create_fn)(D3DKMT_CREATEDEVICE *);
typedef NTSTATUS (APIENTRY *escape_fn)(const D3DKMT_ESCAPE *);
typedef NTSTATUS (APIENTRY *destroy_fn)(const D3DKMT_DESTROYDEVICE *);
typedef NTSTATUS (APIENTRY *close_fn)(const D3DKMT_CLOSEADAPTER *);

static BOOL load(HMODULE module, const char *name, void *target, size_t size)
{
    FARPROC address = GetProcAddress(module, name);
    if (!address || size != sizeof(address))
        return FALSE;
    memcpy(target, &address, size);
    return TRUE;
}

static BOOL parse_hex(const WCHAR *text, uint64_t *value)
{
    WCHAR *end;
    if (!*text || wcsspn(text, L"0123456789abcdefABCDEF") != wcslen(text))
        return FALSE;
    errno = 0;
    *value = wcstoull(text, &end, 16);
    return !errno && !*end;
}

int wmain(int argc, WCHAR **argv)
{
    uint64_t high, low, start;
    if (argc != 6 || wcscmp(argv[1], L"--setup-only") ||
        !parse_hex(argv[2], &high) || high > UINT32_MAX ||
        !parse_hex(argv[3], &low) || low > UINT32_MAX ||
        !parse_hex(argv[4], &start) || !start || start > INT64_MAX ||
        wcsncmp(argv[5], L"PCI\\", 4) || wcslen(argv[5]) >= OSVGPU_CAPTURE_PROBE_INSTANCE_CHARS) {
        fputs("Usage: osvgpu-capture-setup-probe --setup-only LUID-high LUID-low start-id (hex) DEVICE-INSTANCE\n", stderr);
        return 2;
    }

    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi)
        gdi = LoadLibraryExW(L"gdi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    open_fn open_adapter;
    create_fn create_device;
    escape_fn escape;
    destroy_fn destroy_device;
    close_fn close_adapter;
    if (!gdi ||
        !load(gdi, "D3DKMTOpenAdapterFromLuid", &open_adapter, sizeof(open_adapter)) ||
        !load(gdi, "D3DKMTCreateDevice", &create_device, sizeof(create_device)) ||
        !load(gdi, "D3DKMTEscape", &escape, sizeof(escape)) ||
        !load(gdi, "D3DKMTDestroyDevice", &destroy_device, sizeof(destroy_device)) ||
        !load(gdi, "D3DKMTCloseAdapter", &close_adapter, sizeof(close_adapter)))
        return 3;

    D3DKMT_OPENADAPTERFROMLUID open = {.AdapterLuid = {.HighPart = (LONG)high, .LowPart = (DWORD)low}};
    NTSTATUS status = open_adapter(&open);
    printf("open=%08lx\n", (unsigned long)status);
    if (status < 0)
        return 4;
    D3DKMT_CREATEDEVICE device = {.hAdapter = open.hAdapter};
    status = create_device(&device);
    printf("create=%08lx\n", (unsigned long)status);
    int rc = 4;
    if (status >= 0) {
        osvgpu_escape_capture_setup packet = {
            .magic = OSVGPU_ESCAPE_MAGIC, .version = OSVGPU_ESCAPE_VERSION,
            .operation = OSVGPU_ESCAPE_CAPTURE_SETUP_PROBE, .abi = OSVGPU_CAPTURE_PROBE_ABI,
            .expected_start = start, .expected_pid = GetCurrentProcessId(),
        };
        memcpy(packet.instance, argv[5], (wcslen(argv[5]) + 1) * sizeof(WCHAR));
        D3DKMT_ESCAPE args = {
            .hAdapter = open.hAdapter, .hDevice = device.hDevice, .Type = D3DKMT_ESCAPE_DRIVERPRIVATE,
            .Flags = {.HardwareAccess = 1}, .pPrivateDriverData = &packet, .PrivateDriverDataSize = sizeof(packet),
        };
        printf("pid=%" PRIu64 " start=%" PRIx64 " luid=%08" PRIx64 ":%08" PRIx64 "\n",
            packet.expected_pid, start, high, low);
        fflush(stdout);
        status = escape(&args);
        printf("escape=%08lx completed=%u terminal=%08x setup=%08x stage=%u poison=%u count=%u\n",
            (unsigned long)status, packet.completed, packet.final_status, packet.setup_status,
            packet.setup_stage, packet.transport_poisoned, packet.rpc_count);
        if (status >= 0 && packet.completed == 1 && packet.rpc_count <= OSVGPU_CAPTURE_PROBE_RPC_COUNT) {
            BOOL all_acknowledged = TRUE;
            for (unsigned i = 0; i < packet.rpc_count; ++i) {
                if (!packet.rpc[i].sampled || packet.rpc[i].failure_step || packet.rpc[i].header[4])
                    all_acknowledged = FALSE;
                printf("rpc[%u] function=%u seq=%u step=%u sampled=%u", i, packet.rpc[i].function,
                    packet.rpc[i].sequence, packet.rpc[i].failure_step, packet.rpc[i].sampled);
                for (unsigned j = 0; j < 8; ++j)
                    printf(" %08x", packet.rpc[i].header[j]);
                putchar('\n');
            }
            if (!packet.final_status && !packet.setup_status && packet.setup_stage == 9 &&
                !packet.transport_poisoned && packet.rpc_count == OSVGPU_CAPTURE_PROBE_RPC_COUNT &&
                all_acknowledged && packet.rpc[OSVGPU_CAPTURE_PROBE_RPC_COUNT - 1].function == OSVGPU_FN_FREE)
                rc = 0;
        }
        const D3DKMT_DESTROYDEVICE destroy = {.hDevice = device.hDevice};
        if (destroy_device(&destroy) < 0)
            rc = 5;
    }
    const D3DKMT_CLOSEADAPTER close = {.hAdapter = open.hAdapter};
    if (close_adapter(&close) < 0)
        rc = 5;
    return rc;
}
