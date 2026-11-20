#!/usr/bin/env python3
"""Exercise the production dump callback and decoder without a GPU."""

import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/kmd/wddm.c").read_text()


def fragment(start, end):
    return SOURCE.split(start, 1)[1].split(end, 1)[0]


def main():
    stubs = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef char CHAR;
typedef uint32_t ULONG, UINT;
typedef uint64_t ULONGLONG;
typedef int32_t LONG, NTSTATUS;
typedef int64_t LONG64;
typedef unsigned char BOOLEAN;
typedef void *HANDLE;
#define APIENTRY
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define FIELD_OFFSET(t, f) offsetof(t, f)
#define C_ASSERT(x) _Static_assert(x, #x)
#define RtlZeroMemory(p, s) memset(p, 0, s)
#define RtlCopyMemory memcpy
#define ReadULongNoFence(p) (*(p))
#define ReadUCharNoFence(p) (*(p))
#define OSVGPU_GRAPHICS_SEMA_CPU_OFF 4096
typedef struct { ULONG placeholder; } EXTENSION;
typedef struct {
    ULONG Reason, BufferSize;
    void *pBuffer;
    EXTENSION *pExtension;
} DXGKARG_COLLECTDBGINFO;
typedef const DXGKARG_COLLECTDBGINFO *IN_CONST_PDXGKARG_COLLECTDBGINFO;
static LONG64 InterlockedCompareExchange64(volatile LONG64 *p, LONG64 v, LONG64 old)
{ assert(!v && !old); return *p; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG old)
{ assert(!v && !old); return *p; }
typedef struct { ULONG fence_id, dma_bytes, diagnostic_kind; } osvgpu_wddm_submit_packet;
"""
    callback = fragment("/* Keep this dump payload pointer-free and readable without kernel symbols. */",
                        "static NTSTATUS APIENTRY osvgpu_wddm_get_node_metadata")
    adapter = fragment("typedef struct osvgpu_wddm_adapter {", "} osvgpu_wddm_adapter;")
    used = set(re.findall(r"adapter->(\w+)", callback))
    fields = [line for line in adapter.splitlines()
              if re.fullmatch(r"\s*(?:volatile )?\w+\s+(\w+);", line)
              and line.strip().split()[-1][:-1] in used]
    assert len(fields) == len(used)
    adapter = "typedef struct {\n" + "\n".join(fields) + "\n} osvgpu_wddm_adapter;\n"
    packer = "static LONG64 osvgpu_wddm_packet_breadcrumb" + fragment(
        "static LONG64 osvgpu_wddm_packet_breadcrumb", "static NTSTATUS osvgpu_wddm_start_graphics_packet")
    cases = r"""
int main(void)
{
    osvgpu_wddm_submit_packet accepted = {0, 196, 2}, published = {42, 440, 1};
    osvgpu_wddm_adapter adapter = {
        .graphics_last_accepted_packet = osvgpu_wddm_packet_breadcrumb(&accepted),
        .graphics_last_published_packet = osvgpu_wddm_packet_breadcrumb(&published),
        .graphics_submit_active = 1, .graphics_pending_fence_id = 42,
        .graphics_last_reported_fence_id = 41, .graphics_queue_count = 2,
    };
    const ULONG sizes[] = {71, 72, 87, 88, 111, 112};
    for (size_t i = 0; i < sizeof(sizes)/sizeof(sizes[0]); ++i) {
        osvgpu_wddm_debug_snapshot output;
        memset(&output, 0xff, sizeof(output));
        DXGKARG_COLLECTDBGINFO args = {3, sizes[i], &output, NULL};
        assert(!osvgpu_wddm_collect_debug_info(&adapter, &args));
        if (!i) { assert(output.signature[0] == 0); continue; }
        assert(output.version == (i == 5 ? 3u : i >= 3 ? 2u : 1u));
        assert(output.pending_fence == 42 && output.reported_fence == 41);
        if (i == 5) {
            assert(output.accepted_packet == ((2ULL << 48) | (196ULL << 32)));
            assert(output.published_packet == ((1ULL << 48) | (440ULL << 32) | 42));
            assert(output.completed_packet == 0);
        }
        assert(fwrite(&output, 1, output.size, stdout) == output.size);
    }
}
"""
    with tempfile.TemporaryDirectory() as directory:
        source, binary = (Path(directory) / name for name in ("snapshot.c", "snapshot"))
        source.write_text(stubs + adapter + packer + callback + cases)
        subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall",
                        "-Wextra", "-Werror", str(source), "-o", str(binary)], check=True)
        dump = source.with_suffix(".bin")
        dump.write_bytes(subprocess.check_output([binary]))
        decoded = subprocess.check_output([sys.executable, ROOT / "tools/read_wddm_debug_snapshot.py",
                                           dump], text=True)
        assert decoded.count("Snapshot at file offset") == 5
        assert "present fence=0x0 dma_bytes=196" in decoded
        assert "render fence=0x2a dma_bytes=440" in decoded
        assert "completed_packet=0x0 (unobserved)" in decoded
    print("Production dump callback and v1/v2/v3 reader passed")


if __name__ == "__main__":
    main()
