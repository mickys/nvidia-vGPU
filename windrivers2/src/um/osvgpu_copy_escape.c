#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ntddvdeo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osvgpu/escape.h"

typedef struct osvgpu_adapter_info {
    ULONG adapter;
    LUID adapter_luid;
    ULONG number_of_sources;
    BOOL precise_present_regions_preferred;
} osvgpu_adapter_info;

typedef struct osvgpu_enum_adapters2 {
    ULONG number_of_adapters;
    osvgpu_adapter_info *adapters;
} osvgpu_enum_adapters2;

/* Keep this standalone helper buildable without WDK headers.
 * D3DDDI_ESCAPEFLAGS.HardwareAccess is bit 0. */
#define OSVGPU_KMT_ESCAPE_HARDWARE_ACCESS 0x1u

typedef struct osvgpu_kmt_escape {
    ULONG adapter;
    ULONG device;
    ULONG type;
    ULONG flags;
    void *private_data;
    ULONG private_data_size;
    ULONG context;
} osvgpu_kmt_escape;

typedef struct osvgpu_kmt_close_adapter {
    ULONG adapter;
} osvgpu_kmt_close_adapter;

typedef struct osvgpu_open_adapter_from_luid {
    LUID adapter_luid;
    ULONG adapter;
} osvgpu_open_adapter_from_luid;

typedef LONG (WINAPI *osvgpu_escape_fn)(const osvgpu_kmt_escape *args);
typedef LONG (WINAPI *osvgpu_close_adapter_fn)(
    const osvgpu_kmt_close_adapter *args);
typedef LONG (WINAPI *osvgpu_enum_adapters2_fn)(
    const osvgpu_enum_adapters2 *args);
typedef LONG (WINAPI *osvgpu_open_adapter_luid_fn)(
    const osvgpu_open_adapter_from_luid *args);

static BOOL osvgpu_load_proc(HMODULE module, const char *name,
                             void *target, SIZE_T target_size)
{
    FARPROC address = GetProcAddress(module, name);
    if (address == NULL || target_size != sizeof(address))
        return FALSE;
    memcpy(target, &address, target_size);
    return TRUE;
}

static int osvgpu_send_copy(HMODULE gdi32, const ULONG payload[4],
                            ULONG repeat_count)
{
    osvgpu_escape_fn escape;
    osvgpu_close_adapter_fn close_adapter;
    osvgpu_enum_adapters2_fn enum_adapters;
    osvgpu_open_adapter_luid_fn open_adapter;
    osvgpu_kmt_escape escape_args = {0};
    osvgpu_kmt_close_adapter close_args = {0};
    osvgpu_open_adapter_from_luid open_args = {0};
    osvgpu_escape_page_packet packet = {0};
    ULONG expected[OSVGPU_ESCAPE_PAGE_BYTES / sizeof(ULONG)];
    osvgpu_adapter_info adapters[32] = {0};
    osvgpu_enum_adapters2 enum_args = {0};
    LONG status;
    ULONG i;
    ULONG word_index;
    ULONG repeat_index;
    int last_status = 0;

    if (!osvgpu_load_proc(gdi32, "D3DKMTEnumAdapters2",
                          &enum_adapters, sizeof(enum_adapters)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTOpenAdapterFromLuid",
                          &open_adapter, sizeof(open_adapter)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTEscape", &escape, sizeof(escape)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTCloseAdapter", &close_adapter,
                          sizeof(close_adapter))) {
        fwprintf(stderr, L"D3DKMT exports are unavailable in gdi32.dll.\n");
        return 2;
    }

    enum_args.number_of_adapters = _countof(adapters);
    enum_args.adapters = adapters;
    status = enum_adapters(&enum_args);
    if (status < 0) {
        fwprintf(stderr, L"D3DKMTEnumAdapters2 failed: 0x%08lX\n", (ULONG)status);
        return 3;
    }
    if (enum_args.number_of_adapters > _countof(adapters)) {
        fwprintf(stderr, L"D3DKMTEnumAdapters2 returned an unexpected adapter count: %lu\n",
                 enum_args.number_of_adapters);
        return 3;
    }
    for (i = 0; i < enum_args.number_of_adapters; ++i) {
        open_args.adapter_luid = adapters[i].adapter_luid;
        open_args.adapter = 0;
        status = open_adapter(&open_args);
        if (status < 0) {
            last_status = status;
            continue;
        }
        for (repeat_index = 0; repeat_index < repeat_count; ++repeat_index) {
            ZeroMemory(&packet, sizeof(packet));
            packet.magic = OSVGPU_ESCAPE_MAGIC;
            packet.version = OSVGPU_ESCAPE_VERSION;
            packet.operation = OSVGPU_ESCAPE_COPY_PAGE;
            for (word_index = 0; word_index < _countof(expected); ++word_index)
                expected[word_index] =
                    0x6f737667u ^ (word_index * 0x9e3779b9u);
            memcpy(expected, payload, sizeof(ULONG) * 4);
            memcpy(packet.payload, expected, sizeof(expected));
            escape_args.adapter = open_args.adapter;
            escape_args.type = 0; /* D3DKMT_ESCAPE_DRIVERPRIVATE */
            escape_args.private_data = &packet;
            escape_args.private_data_size = sizeof(packet);
            status = escape(&escape_args);
            if (status < 0)
                break;
            if (packet.status != 0 ||
                memcmp(packet.payload, expected, sizeof(expected)) != 0) {
                fwprintf(stderr, L"COPY_PAGE returned mismatched readback (status=0x%08lX).\n",
                         packet.status);
                close_args.adapter = open_args.adapter;
                (void)close_adapter(&close_args);
                return 5;
            }
        }
        close_args.adapter = open_args.adapter;
        (void)close_adapter(&close_args);
        if (status >= 0) {
            wprintf(L"COPY0 transferred and verified %u bytes x %lu on adapter %lu; first words: 0x%08lX 0x%08lX 0x%08lX 0x%08lX\n",
                    OSVGPU_ESCAPE_PAGE_BYTES, repeat_count, i, expected[0],
                    expected[1], expected[2], expected[3]);
            return 0;
        }
        last_status = status;
    }
    fwprintf(stderr, L"No enumerated adapter accepted OSVGPU escape (adapters=%lu, last status=0x%08lX).\n",
             enum_args.number_of_adapters, (ULONG)last_status);
    return 4;
}

static int osvgpu_init_graphics_channel(HMODULE gdi32)
{
    osvgpu_escape_fn escape;
    osvgpu_close_adapter_fn close_adapter;
    osvgpu_enum_adapters2_fn enum_adapters;
    osvgpu_open_adapter_luid_fn open_adapter;
    osvgpu_kmt_escape escape_args = {0};
    osvgpu_kmt_close_adapter close_args = {0};
    osvgpu_open_adapter_from_luid open_args = {0};
    osvgpu_escape_packet packet = {0};
    osvgpu_adapter_info adapters[32] = {0};
    osvgpu_enum_adapters2 enum_args = {_countof(adapters), adapters};
    ULONG i;
    LONG status = -1;

    if (!osvgpu_load_proc(gdi32, "D3DKMTEnumAdapters2", &enum_adapters,
                          sizeof(enum_adapters)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTOpenAdapterFromLuid", &open_adapter,
                          sizeof(open_adapter)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTEscape", &escape, sizeof(escape)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTCloseAdapter", &close_adapter,
                          sizeof(close_adapter)))
        return 2;
    status = enum_adapters(&enum_args);
    if (status < 0 || enum_args.number_of_adapters > _countof(adapters))
        return 3;

    for (i = 0; i < enum_args.number_of_adapters; ++i) {
        open_args.adapter_luid = adapters[i].adapter_luid;
        open_args.adapter = 0;
        status = open_adapter(&open_args);
        if (status < 0)
            continue;
        packet.magic = OSVGPU_ESCAPE_MAGIC;
        packet.version = OSVGPU_ESCAPE_VERSION;
        packet.operation = OSVGPU_ESCAPE_GRAPHICS_INIT;
        packet.status = STATUS_PENDING;
        escape_args.adapter = open_args.adapter;
        escape_args.type = 0; /* D3DKMT_ESCAPE_DRIVERPRIVATE */
        /* Adapter-wide probe. Request Level Two while the Escape runs. */
        escape_args.flags = OSVGPU_KMT_ESCAPE_HARDWARE_ACCESS;
        escape_args.private_data = &packet;
        escape_args.private_data_size = sizeof(packet);
        status = escape(&escape_args);
        close_args.adapter = open_args.adapter;
        (void)close_adapter(&close_args);
        if (status >= 0 && packet.status == 0) {
            wprintf(L"NVIDIA graphics channel completed its semaphore probe on adapter %lu. This confirms channel submission, not 3D rendering.\n",
                    i);
            return 0;
        }
        fwprintf(stderr, L"Graphics-channel initialization failed on adapter %lu: escape=0x%08lX driver=0x%08lX.\n",
                 i, (ULONG)status, packet.status);
    }
    return 4;
}

/* --va-remap <hex address>: needs a miniport built with the test-only switch
 * OSVGPU_INTERNAL_VA_REMAP_PROBE. */
static int osvgpu_va_remap(HMODULE gdi32, uint64_t address)
{
    osvgpu_enum_adapters2_fn enum_adapters;
    osvgpu_open_adapter_luid_fn open_adapter;
    osvgpu_escape_fn escape;
    osvgpu_close_adapter_fn close_adapter;
    osvgpu_adapter_info adapters[32] = {0};
    osvgpu_enum_adapters2 enum_args = {_countof(adapters), adapters};
    ULONG i;
    LONG status;

    if (!osvgpu_load_proc(gdi32, "D3DKMTEnumAdapters2", &enum_adapters,
                          sizeof(enum_adapters)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTOpenAdapterFromLuid", &open_adapter,
                          sizeof(open_adapter)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTEscape", &escape, sizeof(escape)) ||
        !osvgpu_load_proc(gdi32, "D3DKMTCloseAdapter", &close_adapter,
                          sizeof(close_adapter)))
        return 2;
    status = enum_adapters(&enum_args);
    if (status < 0 || enum_args.number_of_adapters > _countof(adapters))
        return 3;
    for (i = 0; i < enum_args.number_of_adapters; ++i) {
        osvgpu_open_adapter_from_luid open_args = {adapters[i].adapter_luid, 0};
        osvgpu_kmt_escape args = {0};
        osvgpu_kmt_close_adapter close_args;
        osvgpu_escape_va_remap probe = {0};
        if (open_adapter(&open_args) < 0)
            continue;
        probe.magic = OSVGPU_ESCAPE_MAGIC;
        probe.version = OSVGPU_ESCAPE_VERSION;
        probe.operation = OSVGPU_ESCAPE_VA_REMAP_PROBE;
        probe.status = 0x103u; /* STATUS_PENDING */
        probe.gpu_va = address;
        args.adapter = open_args.adapter;
        args.flags = OSVGPU_KMT_ESCAPE_HARDWARE_ACCESS;
        args.private_data = &probe;
        args.private_data_size = sizeof(probe);
        status = escape(&args);
        close_args.adapter = open_args.adapter;
        (void)close_adapter(&close_args);
        if (status < 0)
            continue;
        const int passed = !probe.status && probe.stages == OSVGPU_VA_PROBE_ALL;
        wprintf(L"VA remap probe %ls: va=0x%llx status=0x%08x stages=0x%03x host_result=0x%08x refused_function=%u\n"
                L"  reserved_va=0x%llx mapped_va=0x%llx read A=0x%08x B=0x%08x A=0x%08x\n",
                passed ? L"PASS" : L"FAIL", (unsigned long long)probe.gpu_va,
                probe.status, probe.stages, probe.host_result, probe.refused_function,
                (unsigned long long)probe.reserved_va, (unsigned long long)probe.mapped_va,
                probe.read_word[0], probe.read_word[1], probe.read_word[2]);
        return passed ? 0 : 5;
    }
    fwprintf(stderr, L"No adapter accepted the VA remap escape (test switch not built?).\n");
    return 4;
}

int wmain(int argc, wchar_t **argv)
{
    ULONG payload[4] = {
        0x4f535647u, 0x5055434fu, 0x00000001u, 0x20261114u
    };
    HMODULE gdi32;
    DWORD index;
    ULONG repeat_count = 1;
    BOOL graphics_init = FALSE;

    if (argc == 3 && wcscmp(argv[1], L"--va-remap") == 0) {
        gdi32 = LoadLibraryW(L"gdi32.dll");
        if (gdi32 == NULL)
            return 2;
        index = (DWORD)osvgpu_va_remap(gdi32, _wcstoui64(argv[2], NULL, 0));
        FreeLibrary(gdi32);
        return (int)index;
    }
    if (argc == 2 && wcscmp(argv[1], L"--graphics-init") == 0) {
        graphics_init = TRUE;
    } else if (argc == 3 && wcscmp(argv[1], L"--repeat") == 0) {
        repeat_count = wcstoul(argv[2], NULL, 0);
        if (repeat_count == 0 || repeat_count > 65535) {
            fwprintf(stderr, L"repeat count must be between 1 and 65535.\n");
            return 1;
        }
    } else if (argc == 5) {
        for (index = 0; index < 4; ++index)
            payload[index] = wcstoul(argv[index + 1], NULL, 0);
    } else if (argc != 1) {
        fwprintf(stderr, L"usage: osvgpu-copy-escape.exe [word0 word1 word2 word3] | --repeat count | --graphics-init | --va-remap address\n");
        return 1;
    }

    gdi32 = LoadLibraryW(L"gdi32.dll");
    if (gdi32 == NULL) {
        fwprintf(stderr, L"Cannot load gdi32.dll: %lu\n", GetLastError());
        return 2;
    }
    index = (DWORD)(graphics_init ? osvgpu_init_graphics_channel(gdi32) :
        osvgpu_send_copy(gdi32, payload, repeat_count));
    FreeLibrary(gdi32);
    return (int)index;
}
