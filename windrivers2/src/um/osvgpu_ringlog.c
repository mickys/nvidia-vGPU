/* SPDX-License-Identifier: MIT */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "osvgpu_ringlog_snapshot.h"

/* Standalone MinGW build. Match the GDI D3DKMT structures. */
typedef struct {
    ULONG adapter;
    LUID luid;
    ULONG sources;
    BOOL precise_regions;
} adapter_info;

typedef struct {
    ULONG count;
    adapter_info *adapters;
} enum_adapters;

typedef struct {
    ULONG adapter, device, type, flags;
    void *data;
    ULONG bytes, context;
} escape_args;

extern LONG WINAPI D3DKMTEnumAdapters2(const enum_adapters *);
extern LONG WINAPI D3DKMTCloseAdapter(const ULONG *);
extern LONG WINAPI D3DKMTEscape(const escape_args *);

_Static_assert(sizeof(osvgpu_ringlog_escape) == 2096, "snapshot packet size");
_Static_assert(offsetof(osvgpu_ringlog_escape, header) == 16, "snapshot offset");

static int32_t query_adapter(void *context, osvgpu_ringlog_escape *packet, size_t capacity)
{
    const escape_args args = {
        .adapter = *(const ULONG *)context,
        .type = 0, /* D3DKMT_ESCAPE_DRIVERPRIVATE */
        .data = packet,
        .bytes = (ULONG)capacity,
    };
    return D3DKMTEscape(&args);
}

static size_t read_snapshot(osvgpu_ringlog_escape *packet)
{
    enum_adapters list = {0};
    LONG status = D3DKMTEnumAdapters2(&list);
    if (status < 0) {
        fprintf(stderr, "adapter enumeration count failed: NTSTATUS 0x%08lx\n",
                (unsigned long)status);
        return 0;
    }
    if (!list.count) {
        fputs("adapter enumeration returned no adapters\n", stderr);
        return 0;
    }

    ULONG capacity = list.count;
    list.adapters = calloc(capacity, sizeof(*list.adapters));
    if (!list.adapters) {
        fputs("could not allocate adapter enumeration buffer\n", stderr);
        return 0;
    }

    size_t bytes = 0;
    status = D3DKMTEnumAdapters2(&list);
    if (status < 0) {
        fprintf(stderr, "adapter enumeration list failed: NTSTATUS 0x%08lx\n",
                (unsigned long)status);
    } else if (list.count > capacity) {
        fprintf(stderr, "adapter enumeration returned %lu entries for capacity %lu\n",
                list.count, capacity);
    } else if (!list.count) {
        fputs("adapter enumeration returned no adapters\n", stderr);
    } else {
        for (ULONG i = 0; i < list.count; ++i) {
            adapter_info *entry = &list.adapters[i];
            if (!bytes) {
                int32_t escape_status;
                bytes = ringlog_snapshot(query_adapter, &entry->adapter, packet,
                                         &escape_status);
                if (escape_status < 0) {
                    fprintf(stderr, "adapter LUID %08lx:%08lx: escape failed: NTSTATUS 0x%08lx\n",
                            (unsigned long)entry->luid.HighPart, entry->luid.LowPart,
                            (unsigned long)(uint32_t)escape_status);
                } else if (!bytes) {
                    fprintf(stderr, "adapter LUID %08lx:%08lx: invalid ring log packet\n",
                            (unsigned long)entry->luid.HighPart, entry->luid.LowPart);
                }
            }
            (void)D3DKMTCloseAdapter(&entry->adapter);
        }
    }
    free(list.adapters);
    return bytes;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 3 || wcscmp(argv[1], L"--out") || !argv[2][0]) {
        fputs("usage: osvgpu-ringlog.exe --out <file>\n", stderr);
        return EXIT_FAILURE;
    }
    osvgpu_ringlog_escape packet;
    const size_t bytes = read_snapshot(&packet);
    if (!bytes) {
        fputs("no adapter returned a valid ring log snapshot\n", stderr);
        return EXIT_FAILURE;
    }

    HANDLE file = CreateFileW(argv[2], GENERIC_WRITE, 0, NULL, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "open ring log failed: %lu\n", GetLastError());
        return EXIT_FAILURE;
    }
    const char *raw = (const char *)&packet + offsetof(osvgpu_ringlog_escape, header);
    DWORD written = 0;
    BOOL complete = WriteFile(file, raw, (DWORD)bytes, &written, NULL);
    BOOL closed = CloseHandle(file);
    if (!complete || written != bytes || !closed ||
        printf("EVENTS %u\n", packet.header.count) < 0 || fflush(stdout)) {
        (void)DeleteFileW(argv[2]);
        fputs("could not write ring log\n", stderr);
        return EXIT_FAILURE;
    }
    return 0;
}
