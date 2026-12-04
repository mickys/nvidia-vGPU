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

static int query_adapter(void *context, osvgpu_ringlog_escape *packet, size_t capacity)
{
    const escape_args args = {
        .adapter = *(const ULONG *)context,
        .type = 0, /* D3DKMT_ESCAPE_DRIVERPRIVATE */
        .data = packet,
        .bytes = (ULONG)capacity,
    };
    return D3DKMTEscape(&args) >= 0;
}

static size_t read_snapshot(osvgpu_ringlog_escape *packet)
{
    enum_adapters list = {0};
    if (D3DKMTEnumAdapters2(&list) < 0 || !list.count)
        return 0;

    ULONG capacity = list.count;
    list.adapters = calloc(capacity, sizeof(*list.adapters));
    if (!list.adapters)
        return 0;

    size_t bytes = 0;
    if (D3DKMTEnumAdapters2(&list) >= 0 && list.count <= capacity) {
        for (ULONG i = 0; i < list.count; ++i) {
            ULONG *adapter = &list.adapters[i].adapter;
            if (!bytes)
                bytes = ringlog_snapshot(query_adapter, adapter, packet);
            (void)D3DKMTCloseAdapter(adapter);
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
