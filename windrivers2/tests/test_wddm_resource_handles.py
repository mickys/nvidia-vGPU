#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the miniport's allocate and free paths against a mock host far past the
16-bit handle space. The host rejects a handle it still holds."""
import os
import re
import shlex
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
kmd = (ROOT / "src/kmd/wddm.c").read_text()


def function(name):
    # Prototypes end in ';' before any brace and do not match.
    return re.search(rf"^static [^\n;]*\n?[^\n;]*\bosvgpu_wddm_{name}\([^;{{]*\{{.*?^\}}",
                     kmd, re.M | re.S)[0]


def block(first, last):
    start = kmd.index(first)
    return kmd[start:kmd.index(last, start) + len(last)]


def define(name):
    return re.search(rf"^#define {name}\b(?:[^\n]*\\\n)*[^\n]*$", kmd, re.M)[0]


handle_types = block("#define OSVGPU_RUNTIME_RESOURCE_HANDLE_BASE",
                     "} osvgpu_wddm_resource_handles;")
bodies = "\n\n".join(function(name) for name in (
    "release_pfn_tables", "reserve_resource_handle", "release_resource_handle",
    "allocate_gpu_backing", "free_gpu_backing"))
history = (ROOT / "src/kmd/osvgpu_wddm_va_history.inc").read_text()
# The fixed handles of the two families resources allocate from (#339): each one
# is asserted at or below the base in wddm.c, and the mapping code names none of
# them as a bare number.
fixed = dict(re.findall(r"^#define +(\w+)\s+\(?(0xc1d[39][0-9a-fA-F]{4})",
                        "".join(header.read_text() for header in
                                sorted((ROOT / "include/osvgpu").glob("*.h"))), re.M))
assert fixed and len(set(fixed.values())) == len(fixed)
unasserted = sorted(name for name in fixed
                    if f"\nOSVGPU_ASSERT_FIXED_HANDLE({name});\n" not in kmd)
assert not unasserted, f"no C_ASSERT for {unasserted}"
for path in (ROOT / "src/kmd/wddm.c", *sorted((ROOT / "src/kmd").glob("osvgpu_wddm_*"))):
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(), flags=re.S)
    bare = set(re.findall(r"0xc1d[39][0-9a-fA-F]{4}", code)) - {"0xc1d30000", "0xc1d90000"}
    assert not bare, f"{path.name} names {sorted(bare)} without a define"
local = {name for name in re.findall(r"\b(OSVGPU_[A-Z0-9_]+)\b", bodies)
         if re.search(rf"^#define {name}\b", kmd, re.M) and name not in handle_types}
defines = "\n".join(define(name) for name in sorted(local))
defines += "\n" + "\n".join(re.findall(r"^#define OSVGPU_VA_(?:MAPPED|FREE) .*$", history, re.M))

fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "osvgpu/mip_layout.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"

typedef uint32_t ULONG, UINT;
typedef int32_t LONG, NTSTATUS;
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef uintptr_t PFN_NUMBER, *PPFN_NUMBER;
typedef void VOID;
typedef struct { PFN_NUMBER *pfns; } *PMDL;
typedef struct { int64_t QuadPart; } PHYSICAL_ADDRESS;
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096u
#define PAGE_SHIFT 12
#define MAXULONG UINT32_MAX
#define MAXULONGLONG UINT64_MAX
#define UINT64_C_(x) x##ull
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_INSUFFICIENT_RESOURCES (-2)
#define STATUS_DEVICE_PROTOCOL_ERROR (-3)
#define STATUS_DATA_ERROR (-4)
#define STATUS_UNSUCCESSFUL (-5)
#define NT_SUCCESS(status) ((status) >= 0)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define KeMemoryBarrier() ((void)0)
#define RtlCopyMemory memcpy
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define POOL_FLAG_NON_PAGED 0
#define ExAllocatePool2(flags, bytes, tag) calloc(1, bytes)
#define ExFreePoolWithTag(p, tag) free(p)
#define MmFreeContiguousMemory(p) free(p)
#define MmGetPhysicalAddress(p) ((PHYSICAL_ADDRESS){(int64_t)(uintptr_t)(p)})
#define MmGetMdlPfnArray(mdl) ((mdl)->pfns)
#define InterlockedCompareExchange(p, value, expected) \
    __sync_val_compare_and_swap(p, expected, value)
#define InterlockedIncrement(p) __sync_add_and_fetch(p, 1)
""" + handle_types + r"""
""" + defines + r"""

typedef struct {
    int rpc_poisoned;
    void *message_page;
    osvgpu_wddm_resource_handles resource_handles;
    ULONGLONG allocation_serial;
} osvgpu_wddm_adapter;
typedef struct {
    osvgpu_umd_resource_desc desc;
    PMDL backing_mdl;
    void *pfn_tables[OSVGPU_RESOURCE_PFN_TABLES];
    ULONG page_count, memory_handle, virtual_handle, handle_suffix;
    ULONGLONG serial, gpu_virtual_address;
    BOOLEAN memory_registered, virtual_reserved;
} osvgpu_wddm_allocation;

/* Mock host: one live bit for each memory and virtual handle. */
static uint8_t live_memory[0x10000], live_virtual[0x10000];
static unsigned live_objects, rpcs;
static enum { OP_NONE, OP_MEMORY, OP_VIRTUAL, OP_MAP, OP_FREE } op;
static ULONG op_handle;
static ULONGLONG op_value, op_size;
static int fail_at = OP_NONE, fail_poisons;

static uint8_t *live_bit(ULONG handle)
{
    assert((handle & 0xffff0000u) == 0xc1d30000u || (handle & 0xffff0000u) == 0xc1d90000u);
    return ((handle & 0xffff0000u) == 0xc1d30000u ? live_memory : live_virtual) + (handle & 0xffffu);
}
int osvgpu_encode_alloc_memory_pages(uint8_t *dst, size_t bytes,
    const osvgpu_alloc_memory *memory, const uint64_t *pfns, uint32_t count, uint32_t sequence)
{ (void)dst; (void)bytes; (void)pfns; (void)count; (void)sequence;
  op = OP_MEMORY; op_handle = memory->h_memory; return OSVGPU_OK; }
int osvgpu_encode_alloc_memory_indirect(uint8_t *dst, size_t bytes,
    const osvgpu_alloc_memory *memory, const uint64_t *tables, uint32_t count, uint32_t sequence)
{ return osvgpu_encode_alloc_memory_pages(dst, bytes, memory, tables, count, sequence); }
int osvgpu_encode_alloc_virtmem_range(uint8_t *dst, size_t bytes,
    const osvgpu_alloc_virtmem *memory, uint32_t sequence)
{ (void)dst; (void)bytes; (void)sequence;
  op = OP_VIRTUAL; op_handle = memory->h_memory; op_size = memory->size; return OSVGPU_OK; }
int osvgpu_encode_map_dma_range(uint8_t *dst, size_t bytes,
    const osvgpu_map_dma *map, uint32_t sequence)
{ (void)dst; (void)bytes; (void)sequence;
  op = OP_MAP; op_handle = map->h_dma; op_value = map->dma_offset;
  assert(*live_bit(map->h_dma) && *live_bit(map->h_memory)); return OSVGPU_OK; }
int osvgpu_encode_free_object(uint8_t *dst, size_t bytes,
    const osvgpu_free_object *object, uint32_t sequence)
{ (void)dst; (void)bytes; (void)sequence;
  op = OP_FREE; op_handle = object->h_object; return OSVGPU_OK; }
static NTSTATUS osvgpu_wddm_rpc_exchange(osvgpu_wddm_adapter *adapter,
    ULONG function_id, ULONG message_bytes, ULONG sequence)
{
    (void)function_id; (void)message_bytes; (void)sequence;
    ++rpcs;
    if ((int)op == fail_at) {
        fail_at = OP_NONE;
        if (fail_poisons) adapter->rpc_poisoned = 1;
        return STATUS_UNSUCCESSFUL;
    }
    if (op == OP_MEMORY || op == OP_VIRTUAL) {
        assert(!*live_bit(op_handle) && "handle issued while the host still holds it");
        *live_bit(op_handle) = 1;
        ++live_objects;
        if (op == OP_VIRTUAL)
            *(uint64_t *)((uint8_t *)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40) =
                0x100000000ull;
    } else if (op == OP_MAP) {
        *(uint64_t *)((uint8_t *)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x28) =
            op_value;
    } else {
        assert(op == OP_FREE && *live_bit(op_handle));
        *live_bit(op_handle) = 0;
        --live_objects;
    }
    return STATUS_SUCCESS;
}
static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *adapter)
{ (void)adapter; return 1; }
static void *osvgpu_wddm_alloc_page(void) { return calloc(1, PAGE_SIZE); }
/* Where the real bodies call the GPU address history, counted by operation.
 * test_wddm_present_pitch.c checks what a record holds. */
static unsigned va_events[3];
static ULONGLONG va_event_address;
#define osvgpu_wddm_va_event(adapter, allocation, operation) \
    (++va_events[operation], va_event_address = (allocation)->gpu_virtual_address)
static void osvgpu_wddm_record_qword(const wchar_t *name, ULONGLONG value)
{ (void)name; (void)value; }
static NTSTATUS osvgpu_wddm_drop_compute_alias(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{ (void)adapter; (void)allocation; return STATUS_SUCCESS; }

""" + bodies + r"""

static uint8_t message[PAGE_SIZE];
static PFN_NUMBER pfn = 0x1234;
static __typeof__(*(PMDL)0) mdl = {&pfn};

static void fresh(osvgpu_wddm_allocation *a)
{
    memset(a, 0, sizeof(*a));
    a->backing_mdl = &mdl;
    a->page_count = 1;
    a->desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    a->desc.allocation_bytes = PAGE_SIZE;
}
static unsigned held(const osvgpu_wddm_adapter *adapter)
{
    unsigned count = 0;
    for (size_t i = 0; i < sizeof(adapter->resource_handles.used) / 4u; ++i)
        count += (unsigned)__builtin_popcount((uint32_t)adapter->resource_handles.used[i]);
    return count;
}

int main(void)
{
    static osvgpu_wddm_adapter adapter;
    /* The host holds every fixed handle throughout, as live channels would. */
    static const ULONG fixed_handles[] = {FIXED_HANDLES};
    for (size_t i = 0; i < sizeof(fixed_handles) / sizeof(fixed_handles[0]); ++i)
        *live_bit(fixed_handles[i]) = 1;
    static osvgpu_wddm_allocation all[OSVGPU_RUNTIME_RESOURCE_HANDLES], one, kept;
    adapter.message_page = message;

    /* Churn: three times the handle space, with one long-lived allocation. */
    fresh(&kept);
    assert(!osvgpu_wddm_allocate_gpu_backing(&adapter, &kept));
    assert(va_events[OSVGPU_VA_MAPPED] == 1 && !va_events[OSVGPU_VA_FREE] &&
        kept.gpu_virtual_address && va_event_address == kept.gpu_virtual_address);
    ULONGLONG serial = kept.serial;
    for (unsigned i = 0; i < 200000u; ++i) {
        fresh(&one);
        const NTSTATUS status = osvgpu_wddm_allocate_gpu_backing(&adapter, &one);
        if (status) {
            fprintf(stderr, "allocation %u failed (%d)\n", i + 2u, status);
            return 1;
        }
        assert(one.serial > serial && one.memory_handle != kept.memory_handle);
        serial = one.serial;
        assert(!osvgpu_wddm_free_gpu_backing(&adapter, &one));
        assert(!one.handle_suffix);
    }
    const ULONGLONG kept_address = kept.gpu_virtual_address;
    assert(!osvgpu_wddm_free_gpu_backing(&adapter, &kept));
    assert(!held(&adapter) && !live_objects);
    /* One free record, taken while the address was still there. */
    assert(va_events[OSVGPU_VA_MAPPED] == 200001u &&
        va_events[OSVGPU_VA_FREE] == 200001u && va_event_address == kept_address);

    /* The limit is on live allocations. */
    for (unsigned i = 0; i < OSVGPU_RUNTIME_RESOURCE_HANDLES; ++i) {
        fresh(&all[i]);
        assert(!osvgpu_wddm_allocate_gpu_backing(&adapter, &all[i]));
    }
    fresh(&one);
    const unsigned before = rpcs;
    assert(osvgpu_wddm_allocate_gpu_backing(&adapter, &one) == STATUS_INSUFFICIENT_RESOURCES);
    assert(rpcs == before && !one.handle_suffix);
    const ULONG freed = all[1000].handle_suffix;
    assert(!osvgpu_wddm_free_gpu_backing(&adapter, &all[1000]));
    assert(!osvgpu_wddm_allocate_gpu_backing(&adapter, &one) && one.handle_suffix == freed);
    assert(!osvgpu_wddm_free_gpu_backing(&adapter, &one));
    for (unsigned i = 0; i < OSVGPU_RUNTIME_RESOURCE_HANDLES; ++i)
        assert(!osvgpu_wddm_free_gpu_backing(&adapter, &all[i]));
    assert(!held(&adapter) && !live_objects);

    /* A host that refuses any allocation step holds nothing after cleanup. */
    for (int stage = OP_MEMORY; stage <= OP_MAP; ++stage) {
        fresh(&one);
        fail_at = stage;
        const unsigned mapped = va_events[OSVGPU_VA_MAPPED];
        const unsigned freed_events = va_events[OSVGPU_VA_FREE];
        assert(osvgpu_wddm_allocate_gpu_backing(&adapter, &one));
        assert(held(&adapter) == 1u);
        assert(!osvgpu_wddm_free_gpu_backing(&adapter, &one));
        /* Never mapped, so no address to record on either side. */
        assert(va_events[OSVGPU_VA_MAPPED] == mapped &&
            va_events[OSVGPU_VA_FREE] == freed_events);
        assert(!held(&adapter) && !live_objects);
    }

    /* A refused free keeps the suffix until a later free succeeds. */
    fresh(&one);
    assert(!osvgpu_wddm_allocate_gpu_backing(&adapter, &one));
    fail_at = OP_FREE;
    assert(osvgpu_wddm_free_gpu_backing(&adapter, &one));
    assert(held(&adapter) == 1u && live_objects == 2u);
    assert(!osvgpu_wddm_free_gpu_backing(&adapter, &one));
    assert(!held(&adapter) && !live_objects);

    /* An uncertain reply poisons the channel: the suffix is never reused. */
    for (int stage = OP_MEMORY; stage <= OP_MAP; ++stage) {
        static osvgpu_wddm_adapter lost;
        memset(&lost, 0, sizeof(lost));
        memset(live_memory, 0, sizeof(live_memory));
        memset(live_virtual, 0, sizeof(live_virtual));
        live_objects = 0;
        lost.message_page = message;
        fresh(&one);
        fail_at = stage;
        fail_poisons = 1;
        assert(osvgpu_wddm_allocate_gpu_backing(&lost, &one));
        assert(osvgpu_wddm_free_gpu_backing(&lost, &one));
        assert(held(&lost) == 1u && one.handle_suffix);
        fail_poisons = 0;
    }
    printf("resource handles: 200000 allocate/free cycles, exhaustion, refusal and poisoned replies "
        "passed with %zu fixed handles held\n", sizeof((ULONG[]){FIXED_HANDLES}) / sizeof(ULONG));
    return 0;
}
"""

assert fixture.count("FIXED_HANDLES}") == 2
fixture = fixture.replace("FIXED_HANDLES}",
                          ", ".join(f"{value}u" for value in fixed.values()) + "}")

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / "resource_handles.c"
    binary = Path(directory) / "resource_handles"
    source.write_text(fixture)
    subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Werror",
                    "-Wno-unused-function", "-Wno-unused-variable", "-I", str(ROOT / "include"),
                    str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
