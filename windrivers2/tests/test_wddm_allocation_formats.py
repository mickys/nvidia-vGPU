#!/usr/bin/env python3
"""Run the real pre-MDL format checks and the proposed PROGRAM fixture."""

import argparse
import hashlib
import os
import re
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


# G03 limited position-only triangle. The GS hashes are from the original
# Round 30 manifest. VS/PS outputs were reproduced with the archived Round
# 30 and 31 compilers from the same Round 31 hash-verified DXBC inputs.
TRIANGLE = {
    "vs": ("VERTEX", 80,
           "82885b2a96db587787c2c13a98dcca81fc280f39470cdeba5f586657cb8a0660",
           "ad3bbb1b285200d8804bb91d1fb7b51f66c63a8b0c4a04cae348da1e56bc2487"),
    "gs": ("GEOMETRY", 304,
           "c46eb1bbd6cea8dee04b32d05c567810c1510a2e6ea9021db11a3893591ea68c",
           "323a75a96f61c7648f41acb02a5aa33c4454f221313b684f536f41503d5cd047"),
    "ps": ("PIXEL", 112,
           "fa27f4df306143bb53f826885d08ab18239f520ce48f6338288572a4c87b88e9",
           "a7a84ea22f5c2a523bc4f249c32e8a02704895be9a97c00ca135ffc67815bbad"),
}


def triangle_source(directory):
    if directory is None:
        return ""

    arrays = []
    stages = []
    for name, (stage, code_bytes, sph_hash, code_hash) in TRIANGLE.items():
        for kind, size, expected_hash in (("sph", 128, sph_hash),
                                          ("code", code_bytes, code_hash)):
            path = directory / f"{name}.{kind}"
            data = path.read_bytes()
            if len(data) != size or hashlib.sha256(data).hexdigest() != expected_hash:
                raise SystemExit(f"Triangle fixture length or SHA-256 mismatch: {path}")
            print(f"{name}.{kind}: {size} bytes, SHA-256 {expected_hash}", flush=True)
            values = ", ".join(str(byte) for byte in data)
            arrays.append(f"static const unsigned char {name}_{kind}[] = {{{values}}};")
        stages.append(f"    [OSVGPU_SHADER_{stage}] = "
                      f"{{{name}_sph, {name}_code, sizeof({name}_code), 24}},")

    return "\n".join(["#define VERIFIED_TRIANGLE 1", *arrays,
                      "static const struct program_input triangle[] = {", *stages, "};"])


BACKING_FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ULONG, UINT, BOOLEAN;
typedef uint64_t ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef void *PVOID;
typedef struct { long long QuadPart; } PHYSICAL_ADDRESS;
typedef struct { unsigned char *pages; size_t bytes; } MDL, *PMDL;
#define TRUE 1
#define FALSE 0
#define MAXLONGLONG INT64_MAX
#define PAGE_SIZE 4096u
#define STATUS_INSUFFICIENT_RESOURCES (-2)
#define EXCEPTION_EXECUTE_HANDLER 1
#define GetExceptionCode() (-3)
#define __try if (1)
#define __except(filter) else
enum { MmCached, KernelMode, UserMode, IoModifyAccess, NormalPagePriority = 8,
       MdlMappingNoExecute = 16 };

static unsigned page_allocations, user_probes;

static PMDL new_mdl(void *pages, size_t bytes)
{
    PMDL mdl = calloc(1, sizeof(*mdl));
    assert(mdl);
    mdl->pages = pages;
    mdl->bytes = bytes;
    return mdl;
}
static PMDL MmAllocatePagesForMdl(PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high,
                                  PHYSICAL_ADDRESS skip, size_t bytes)
{
    (void)low; (void)high; (void)skip;
    void *pages = malloc(bytes);
    assert(pages);
    memset(pages, 0xa5, bytes); /* Pages arrive holding someone's old data. */
    ++page_allocations;
    return new_mdl(pages, bytes);
}
#define MmGetMdlByteCount(mdl) ((mdl)->bytes)
#define MmMapLockedPagesSpecifyCache(mdl, mode, cache, base, check, priority) ((void *)(mdl)->pages)
#define MmFreePagesFromMdl(mdl) free((mdl)->pages)
#define ExFreePool(pointer) free(pointer)
#define IoAllocateMdl(va, bytes, secondary, quota, irp) new_mdl((va), (bytes))
#define MmProbeAndLockPages(mdl, mode, access) (++user_probes)
#define MmGetSystemAddressForMdlSafe(mdl, flags) ((void *)(mdl)->pages)
#define MmUnlockPages(mdl) ((void)(mdl))
#define IoFreeMdl(mdl) free(mdl)
#define RtlZeroMemory(pointer, bytes) memset((pointer), 0, (bytes))
#define osvgpu_wddm_mode_result(operation, status) (status)

struct outcome {
    unsigned char *system_address;
    PMDL mdl;
    int owns, existing_sysmem, cached;
};

static int back(int owns_backing_pages, int section_backed, void *user, struct outcome *out)
{
    struct { uint32_t allocation_bytes; uint64_t user_address; } normalized_desc =
        {PAGE_SIZE, (uintptr_t)user}, *desc = &normalized_desc;
    struct { struct { unsigned ExistingSysMem : 1, Cached : 1; } FlagsWddm2; } info = {{0, 0}},
        *allocation_info = &info;
    PMDL backing_mdl = NULL;
    PVOID backing_system_address = NULL;
@BACKING@
@FLAGS@
    *out = (struct outcome){backing_system_address, backing_mdl, owns_backing_pages,
        info.FlagsWddm2.ExistingSysMem, info.FlagsWddm2.Cached};
    return 0;
}

int main(void)
{
    static unsigned char user[PAGE_SIZE];
    struct outcome result;

    /* A private resource that carries the section-backed description is, to
     * the miniport, the same input as a shared one. It must reach none of the
     * caller's memory: fresh pages, cleared, and left for VidMm to back. */
    memset(user, 0x5a, sizeof(user));
    assert(!back(FALSE, TRUE, NULL, &result));
    assert(page_allocations == 1 && user_probes == 0);
    assert(result.owns && !result.existing_sysmem && !result.cached);
    for (size_t i = 0; i < PAGE_SIZE; ++i) assert(result.system_address[i] == 0);
    MmFreePagesFromMdl(result.mdl);
    ExFreePool(result.mdl);

    /* Control: an ordinary resource locks the caller's pages as they are. */
    page_allocations = user_probes = 0;
    assert(!back(FALSE, FALSE, user, &result));
    assert(page_allocations == 0 && user_probes == 1);
    assert(!result.owns && result.existing_sysmem && result.cached);
    assert(result.system_address == user && user[0] == 0x5a && user[PAGE_SIZE - 1] == 0x5a);
    IoFreeMdl(result.mdl);
    return 0;
}
"""


PAGING_FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ULONG, UINT, BOOLEAN;
typedef uint64_t ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef unsigned char KIRQL, *PUCHAR;
typedef size_t SIZE_T;
typedef void *PVOID, *HANDLE;
typedef int32_t NTSTATUS;
typedef uintptr_t PFN_NUMBER;
#define APIENTRY
#define VOID void
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096u
#define PAGE_SHIFT 12
#define NT_SUCCESS(status) ((status) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_INSUFFICIENT_RESOURCES (-2)
#define STATUS_NOT_SUPPORTED (-4)
#define HOST_REFUSED (-5)
#define EXCEPTION_EXECUTE_HANDLER 1
#define GetExceptionCode() (-3)
#define __try if (1)
#define __except(filter) else
enum { KernelMode, IoModifyAccess, NormalPagePriority = 8, MdlMappingNoExecute = 16 };
enum { DXGK_OPERATION_MAP_APERTURE_SEGMENT = 1, DXGK_OPERATION_UNMAP_APERTURE_SEGMENT };
#define OSVGPU_APERTURE_SEGMENT_ID 1u
#define OSVGPU_APERTURE_PAGE_COUNT 64u
#define OSVGPU_WDDM_ALLOCATION_MAGIC 0x414c4c4fu
#define PAGES 4u
#define FRAMES 4096u

typedef struct { ULONG ByteCount, ByteOffset; PFN_NUMBER pfns[PAGES]; } MDL, *PMDL;

/* held: how many live owners (a page lock or the driver's own allocation) keep
 * a frame. gpu: the frames the host GPU can reach through the allocation. */
static int held[FRAMES], gpu[FRAMES];
static unsigned rpcs;
static BOOLEAN refuse_free, refuse_register;

static void gpu_reaches_only_held_pages(void)
{
    for (unsigned i = 0; i < FRAMES; ++i) assert(!gpu[i] || held[i] > 0);
}
static PMDL describe(PFN_NUMBER first)
{
    PMDL mdl = calloc(1, sizeof(*mdl));
    assert(mdl);
    mdl->ByteCount = PAGES * PAGE_SIZE;
    for (unsigned i = 0; i < PAGES; ++i) mdl->pfns[i] = first + i;
    return mdl;
}
static void drop(PMDL mdl)
{
    for (unsigned i = 0; i < PAGES; ++i) {
        assert(held[mdl->pfns[i]] > 0);
        --held[mdl->pfns[i]];
    }
    gpu_reaches_only_held_pages();
}
#define MmGetMdlPfnArray(mdl) ((mdl)->pfns)
#define MmGetSystemAddressForMdlSafe(mdl, flags) ((PVOID)((mdl)->pfns[0] * PAGE_SIZE))
static PMDL IoAllocateMdl(PVOID address, ULONG bytes, int secondary, int quota, PVOID irp)
{
    (void)secondary; (void)quota; (void)irp;
    assert(bytes == PAGES * PAGE_SIZE);
    return describe((PFN_NUMBER)address / PAGE_SIZE);
}
static void MmProbeAndLockPages(PMDL mdl, int mode, int access)
{
    (void)mode; (void)access;
    for (unsigned i = 0; i < PAGES; ++i) ++held[mdl->pfns[i]];
}
#define MmUnlockPages(mdl) drop(mdl)
#define MmFreePagesFromMdl(mdl) drop(mdl)
#define MmUnmapLockedPages(address, mdl) ((void)(mdl))
#define ExFreePool(mdl) free(mdl)
#define IoFreeMdl(mdl) free(mdl)

typedef struct {
    int escape_mutex, aperture_lock;
    PFN_NUMBER aperture_pfns[OSVGPU_APERTURE_PAGE_COUNT];
    int aperture_map_calls, aperture_unmap_calls;
    struct { int mutex; } post;
} osvgpu_wddm_adapter;
/* The boot framebuffer copy reads the primary's pages under post.mutex, so the
 * paging paths must hold it whenever they release an allocation's backing. */
static int post_mutex_held;
/* Before it frees a GPU address, a paging path waits for the queued packets that
 * may list the allocation (card #201), without escape_mutex, which an engine
 * reset takes. test_wddm_present_pitch.c runs the wait itself. */
static int escape_mutex_held, drained;
#define LAST_USE 42
typedef struct {
    ULONG magic;
    BOOLEAN is_standard, section_backed, owns_backing_pages, memory_registered;
    PMDL backing_mdl;
    PVOID backing_system_address;
    ULONGLONG gpu_virtual_address;
    long long last_dma_epoch;
    SIZE_T page_count;
    struct { ULONG allocation_bytes; ULONGLONG user_address, gpu_virtual_address; } desc;
} osvgpu_wddm_allocation;
typedef struct {
    int Operation;
    struct { UINT SegmentId; SIZE_T OffsetInPages, NumberOfPages; PMDL pMdl;
             ULONG MdlOffset; HANDLE hAllocation; } MapApertureSegment;
    struct { UINT SegmentId; SIZE_T OffsetInPages, NumberOfPages;
             struct { long long QuadPart; } DummyPage; HANDLE hAllocation; } UnmapApertureSegment;
} DXGKARG_BUILDPAGINGBUFFER, *IN_PDXGKARG_BUILDPAGINGBUFFER;

static osvgpu_wddm_adapter *paging_adapter;
static void lock(int *mutex)
{
    if (paging_adapter && mutex == &paging_adapter->escape_mutex)
        assert(escape_mutex_held++ == 0);
    if (paging_adapter && mutex == &paging_adapter->post.mutex)
        assert(post_mutex_held++ == 0);
}
static void unlock(int *mutex)
{
    if (paging_adapter && mutex == &paging_adapter->escape_mutex)
        assert(escape_mutex_held-- == 1);
    if (paging_adapter && mutex == &paging_adapter->post.mutex)
        assert(post_mutex_held-- == 1);
}
#define ExAcquireFastMutex(mutex) lock(mutex)
#define ExReleaseFastMutex(mutex) unlock(mutex)
/* wddm.c's release, which also writes a waiting failure record. */
#define osvgpu_wddm_escape_unlock(adapter) unlock(&(adapter)->escape_mutex)
#define KeAcquireSpinLock(lock, old) ((void)(lock), *(old) = 0)
#define KeReleaseSpinLock(lock, old) ((void)(lock), (void)(old))
#define InterlockedIncrement(value) (++*(value))
#define InterlockedCompareExchange64(value, exchange, comparand) (*(value))
static void osvgpu_wddm_drain_va_users(osvgpu_wddm_adapter *adapter, ULONGLONG last_use)
{
    (void)adapter;
    assert(!escape_mutex_held && !post_mutex_held && last_use == LAST_USE);
    drained = 1;
}
#define osvgpu_wddm_record_qword(name, value) ((void)(value))
/* The GPU address history is checked in test_wddm_present_pitch.c. */
#define osvgpu_wddm_export_va_free_queued(adapter) ((void)(adapter))
#define osvgpu_wddm_mode_result(operation, status) (status)
static void osvgpu_wddm_release_pfn_tables(osvgpu_wddm_allocation *a)
{
    (void)a;
    assert(!paging_adapter || post_mutex_held == 1);
}

/* The host: registration lets the GPU reach the backing pages; a free that it
 * refuses leaves them reachable. */
static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *a)
{
    (void)adapter;
    ++rpcs;
    assert(drained);
    drained = 0;
    if (refuse_free) return HOST_REFUSED;
    memset(gpu, 0, sizeof(gpu));
    a->memory_registered = FALSE;
    a->gpu_virtual_address = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS osvgpu_wddm_allocate_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *a)
{
    (void)adapter;
    ++rpcs;
    for (unsigned i = 0; i < PAGES; ++i) gpu[a->backing_mdl->pfns[i]] = 1;
    a->memory_registered = TRUE;
    a->gpu_virtual_address = 0x200000;
    /* A failed reply leaves it unknown whether the host took the pages. */
    return refuse_register ? HOST_REFUSED : STATUS_SUCCESS;
}

@RELEASE@
@PAGING@

enum { PLACEHOLDER = 100, VIDMM = 500, DUMMY = 9 };

/* As CreateAllocation leaves it: the driver's own pages, published. */
static osvgpu_wddm_allocation created(BOOLEAN standard, BOOLEAN section)
{
    osvgpu_wddm_allocation a = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .is_standard = standard, .section_backed = section, .owns_backing_pages = TRUE,
        .page_count = PAGES, .last_dma_epoch = LAST_USE,
        .desc = {.allocation_bytes = PAGES * PAGE_SIZE}};
    drained = 0;
    memset(held, 0, sizeof(held));
    memset(gpu, 0, sizeof(gpu));
    refuse_free = refuse_register = FALSE;
    rpcs = 0;
    a.backing_mdl = describe(PLACEHOLDER);
    a.backing_system_address = (PVOID)1;
    for (unsigned i = 0; i < PAGES; ++i) held[PLACEHOLDER + i] = gpu[PLACEHOLDER + i] = 1;
    a.memory_registered = TRUE;
    return a;
}
static NTSTATUS page(osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a, PMDL vidmm)
{
    DXGKARG_BUILDPAGINGBUFFER args = {0};
    if (vidmm) {
        args.Operation = DXGK_OPERATION_MAP_APERTURE_SEGMENT;
        args.MapApertureSegment.SegmentId = OSVGPU_APERTURE_SEGMENT_ID;
        args.MapApertureSegment.NumberOfPages = PAGES;
        args.MapApertureSegment.pMdl = vidmm;
        args.MapApertureSegment.hAllocation = a;
    } else {
        args.Operation = DXGK_OPERATION_UNMAP_APERTURE_SEGMENT;
        args.UnmapApertureSegment.SegmentId = OSVGPU_APERTURE_SEGMENT_ID;
        args.UnmapApertureSegment.NumberOfPages = PAGES;
        args.UnmapApertureSegment.DummyPage.QuadPart = (long long)DUMMY << PAGE_SHIFT;
        args.UnmapApertureSegment.hAllocation = a;
    }
    const NTSTATUS status = osvgpu_wddm_build_paging_buffer(adapter, &args);
    gpu_reaches_only_held_pages();
    return status;
}
static int count(const int *frames, unsigned first)
{
    int total = 0;
    for (unsigned i = 0; i < PAGES; ++i) total += frames[first + i];
    return total;
}

int main(void)
{
    static osvgpu_wddm_adapter adapter;
    PMDL vidmm = describe(VIDMM);
    paging_adapter = &adapter;

    for (int standard = 0; standard <= 1; ++standard) {
        /* Map: the GPU moves to VidMm's pages under the driver's own lock,
         * and the placeholder is released only after the host let go of it. */
        osvgpu_wddm_allocation a = created(standard, !standard);
        assert(page(&adapter, &a, vidmm) == STATUS_SUCCESS);
        assert(!a.owns_backing_pages && a.backing_mdl->pfns[0] == VIDMM);
        assert(count(gpu, VIDMM) == PAGES && count(held, VIDMM) == PAGES);
        assert(!count(gpu, PLACEHOLDER) && !count(held, PLACEHOLDER));
        assert(adapter.aperture_pfns[0] == VIDMM);
        const unsigned before = rpcs;
        assert(page(&adapter, &a, vidmm) == STATUS_SUCCESS && rpcs == before);

        /* Unmap: nothing stays reachable or locked. */
        assert(page(&adapter, &a, NULL) == STATUS_SUCCESS);
        assert(!count(gpu, VIDMM) && !count(held, VIDMM) && !a.backing_mdl);
        assert(!a.gpu_virtual_address && adapter.aperture_pfns[0] == DUMMY);

        /* The host refuses to free: whatever it can still reach stays held. */
        a = created(standard, !standard);
        refuse_free = TRUE;
        assert(page(&adapter, &a, vidmm) == HOST_REFUSED);
        assert(a.owns_backing_pages && a.backing_mdl->pfns[0] == PLACEHOLDER);
        assert(count(held, PLACEHOLDER) == PAGES && !count(held, VIDMM));

        a = created(standard, !standard);
        assert(page(&adapter, &a, vidmm) == STATUS_SUCCESS);
        refuse_free = TRUE;
        assert(page(&adapter, &a, NULL) == HOST_REFUSED);
        assert(count(gpu, VIDMM) == PAGES && count(held, VIDMM) == PAGES && a.backing_mdl);

        /* An unknown registration result keeps the new lock. */
        a = created(standard, !standard);
        refuse_register = TRUE;
        assert(page(&adapter, &a, vidmm) == HOST_REFUSED);
        assert(count(held, VIDMM) == PAGES && a.backing_mdl->pfns[0] == VIDMM);
    }

    /* Control: any other allocation keeps its backing; only the aperture
     * table changes. */
    osvgpu_wddm_allocation ordinary = created(FALSE, FALSE);
    assert(page(&adapter, &ordinary, vidmm) == STATUS_SUCCESS);
    assert(!rpcs && ordinary.backing_mdl->pfns[0] == PLACEHOLDER && !count(held, VIDMM));
    assert(page(&adapter, &ordinary, NULL) == STATUS_SUCCESS && !rpcs && ordinary.backing_mdl);
    assert(!post_mutex_held);
    return 0;
}
"""


def check_paging(kmd):
    """Run the miniport's own paging, binding and release code: the GPU must
    never reach a page that the driver no longer holds."""
    release = re.search(r"^static VOID osvgpu_wddm_release_allocation_backing\(\n"
                        r"    osvgpu_wddm_allocation \*allocation\)\n\{.*?^\}", kmd,
                        re.MULTILINE | re.DOTALL)[0]
    paging = kmd[kmd.index("/* Section-backed primaries must use VidMm's pages"):
                 kmd.index("typedef struct osvgpu_wddm_fence_report_context")]
    source = PAGING_FIXTURE.replace("@RELEASE@", release).replace("@PAGING@", paging)
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "paging.c"
        path.write_text(source)
        binary = Path(directory) / "paging"
        cc = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run([*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(path),
                        "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print("WDDM section-backed paging: the GPU reaches only pages the driver holds: passed")


def check_backing(kmd):
    """Run the miniport's own backing code for a section-backed description."""
    create = kmd[kmd.index("static NTSTATUS osvgpu_wddm_create_allocation_impl("):]
    backing = create[create.index("    if (section_backed)\n        owns_backing_pages = TRUE;"):
                     create.index("    if (args->Flags.Resource) {")]
    flags = "\n".join(re.findall(
        r"^    allocation_info->FlagsWddm2\.(?:ExistingSysMem|Cached) = [^\n]+;$",
        create, re.MULTILINE))
    assert flags.count(";") == 2, flags
    source = BACKING_FIXTURE.replace("@BACKING@", backing).replace("@FLAGS@", flags)
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "backing.c"
        path.write_text(source)
        binary = Path(directory) / "backing"
        cc = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run([*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(path),
                        "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print("WDDM section-backed allocation: fresh zeroed pages, no caller memory: passed")


def check_residency_flags(kmd):
    """The WDDM 2 residency flags a new allocation gets, in a default build and
    in a GPU-MMU one. Under GPU-MMU only an allocation marked as accessed
    physically is mapped into the aperture, which is where the miniport gets the
    pages of a standard or section-backed surface (card #270)."""
    create = kmd[kmd.index("static NTSTATUS osvgpu_wddm_create_allocation_impl("):]
    block = create[create.index("    allocation_info->FlagsWddm2.Value = 0;\n"):
                   create.index("    if (args->Flags.Resource && !allocation->is_standard &&\n")]
    source = r"""
#include <assert.h>
#include <string.h>
#define TRUE 1
typedef struct { struct { unsigned Value, CpuVisible, ExistingSysMem, Cached,
    AccessedPhysically; } FlagsWddm2; } ALLOCATION_INFO;
int main(void)
{
    for (int owns_backing_pages = 0; owns_backing_pages < 2; ++owns_backing_pages) {
        ALLOCATION_INFO info, *allocation_info = &info;
        memset(&info, 0xa5, sizeof(info));
        info.FlagsWddm2.AccessedPhysically = 0; /* a flag of the zeroed union */
""" + block + r"""
        assert(info.FlagsWddm2.CpuVisible == 1);
        assert(info.FlagsWddm2.ExistingSysMem == (unsigned)!owns_backing_pages);
        assert(info.FlagsWddm2.Cached == (unsigned)!owns_backing_pages);
        assert(info.FlagsWddm2.AccessedPhysically == OSVGPU_INTERNAL_GPUMMU);
    }
    return 0;
}
"""
    cc = shlex.split(os.environ.get("CC", "cc"))
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "residency.c"
        path.write_text(source)
        for gpummu in (0, 1):
            binary = Path(directory) / f"residency{gpummu}"
            subprocess.run([*cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
                            f"-DOSVGPU_INTERNAL_GPUMMU={gpummu}",
                            "-DOSVGPU_EXPERIMENTAL_CLEAR_REFERENCE=0", str(path),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)
    print("WDDM allocation residency flags: accessed physically only under GPU-MMU: passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--triangle", type=Path, help="directory with verified VS/GS/PS SPH and code")
    args = parser.parse_args()
    inputs = triangle_source(args.triangle)
    kmd = (ROOT / "src/kmd/wddm.c").read_text()
    check_backing(kmd)
    check_residency_flags(kmd)
    check_paging(kmd)
    create = kmd[kmd.index("static NTSTATUS osvgpu_wddm_create_allocation_impl("):]
    validation = create[create.index("    if (allocation_info->pPrivateDriverData != NULL"):
                        create.index("    if (owns_backing_pages) {")]
    backing = kmd[kmd.index("static NTSTATUS osvgpu_wddm_allocate_gpu_backing("):]
    kind_selection = backing[backing.index("    ULONG va_alignment = PAGE_SIZE;"):
                             backing.index("    /* Function 52 reserves")]
    shader = (ROOT / "src/um/osvgpu_umd_shader.inc").read_text()
    upload = shader[shader.index("#define OSVGPU_QUALIFY_PROGRAM_MAGIC"):
                    shader.index("static HRESULT osvgpu_upload_qualification_program")]
    draw = (ROOT / "src/um/osvgpu_umd_draw.inc").read_text()
    geometry_gate = draw[draw.index("    osvgpu_umd_shader *gs = device->shaders[OSVGPU_SHADER_GEOMETRY];"):
                         draw.index("    if(FAILED(vs->native_status)")]
    fixture = r"""
#include <assert.h>
#include <string.h>
#include <wchar.h>
#include "osvgpu/mip_layout.h"
#include "osvgpu/shader.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/wire.h"

typedef uint32_t ULONG, UINT, BOOLEAN;
typedef uint64_t ULONGLONG;
typedef unsigned char BYTE;
typedef osvgpu_umd_standard_desc osvgpu_wddm_primary_desc;
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096u
#define MAXULONG UINT32_MAX
#define MAXULONGLONG UINT64_MAX
#define OSVGPU_WDDM_MAX_ALLOC_PAGES OSVGPU_RESOURCE_MAX_PAGES
#define STATUS_INVALID_PARAMETER (-1)
#define RtlCopyMemory memcpy

static int osvgpu_wddm_mode_result(int operation, int status)
{
    assert(operation == 1);
    return status;
}

static void osvgpu_wddm_record_qword(const wchar_t *name, uint64_t value)
{
    (void)name;
    (void)value;
}

struct backing_test_allocation {
    osvgpu_umd_resource_desc desc;
};

#define ExFreePoolWithTag(ptr, tag) ((void)0)
static int backing_kind(const struct backing_test_allocation *allocation,
                        uint32_t *kind, ULONG *alignment)
{
    osvgpu_alloc_memory memory = {0};
""" + kind_selection + r"""
    *kind = memory.format;
    *alignment = va_alignment;
    return 0;
}
#undef ExFreePoolWithTag

""" + upload + r"""
enum backing { rejected = STATUS_INVALID_PARAMETER, user_pages, driver_pages };

/* DXGKARG_CREATEALLOCATION.Flags.Resource of the modeled call. */
static int creating_resource = 1;

static enum backing classify(void *data, size_t bytes)
{
    struct {
        void *pPrivateDriverData;
        size_t PrivateDriverDataSize;
    } info = {data, bytes}, *allocation_info = &info;
    const struct { struct { UINT Resource; } Flags; } create = {{(UINT)creating_resource}},
        *args = &create;
    (void)args;
    osvgpu_umd_resource_desc normalized_desc = {0}, *desc = &normalized_desc;
    osvgpu_wddm_primary_desc *primary_desc = NULL;
    int owns_backing_pages = FALSE;
    ULONGLONG minimum_bytes;
    size_t page_count;
""" + validation + r"""
    return owns_backing_pages ? driver_pages : user_pages;
}

static void test_allocation_formats(void)
{
    const UINT rgba = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    osvgpu_wddm_primary_desc surface = {
        .magic = OSVGPU_WDDM_PRIMARY_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(surface), .width = 8, .height = 8, .pitch = 32, .format = rgba
    };
    assert(classify(&surface, sizeof(surface)) == driver_pages);
    surface.magic = OSVGPU_WDDM_STANDARD_MAGIC;
    assert(classify(&surface, sizeof(surface)) == driver_pages);
    assert(classify(&surface, sizeof(surface) - 1) == rejected);
    surface.format = 0;
    assert(classify(&surface, sizeof(surface)) == rejected);

    osvgpu_umd_resource_desc resource = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(resource), .width = 8, .height = 8, .pitch = 32,
        .format = rgba, .allocation_bytes = PAGE_SIZE, .user_address = PAGE_SIZE
    };
    assert(classify(&resource, sizeof(resource)) == user_pages);
    /* A shared surface names no creator page, so that other processes can open
     * it: the miniport supplies the backing. Only linear RGBA8 qualifies. */
    {
        osvgpu_umd_resource_desc section = resource;
        section.user_address = 0;
        assert(classify(&section, sizeof(section)) == driver_pages);
        /* Every shared surface is a resource. Outside one, the same
         * description is an ordinary allocation without an address: refused. */
        creating_resource = 0;
        assert(classify(&section, sizeof(section)) == rejected);
        assert(classify(&resource, sizeof(resource)) == user_pages);
        creating_resource = 1;
        section.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        assert(classify(&section, sizeof(section)) == driver_pages);
        section.gpu_virtual_address = PAGE_SIZE;
        assert(classify(&section, sizeof(section)) == rejected);
        section.gpu_virtual_address = 0;
        section.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
        assert(classify(&section, sizeof(section)) == rejected);
        section.flags = 0;
        section.format = OSVGPU_DXGI_FORMAT_RGBA32_FLOAT;
        section.pitch = 128;
        assert(classify(&section, sizeof(section)) == rejected);
    }
    resource.shared_format = OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION;
    assert(classify(&resource, sizeof(resource)) == user_pages);
    assert(classify(&resource, sizeof(resource) - 1) == rejected);
    assert(classify(&resource, sizeof(resource) + 1) == rejected);
    resource.size--;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.size++;
    resource.version++;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION;
    resource.shared_format = OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.shared_format = 0;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_VERSION;
    resource.pitch = 64;
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(classify(&resource, sizeof(resource)) == user_pages);
    resource.flags |= 0x10000u;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    assert(classify(&resource, sizeof(resource)) == user_pages);
    osvgpu_umd_resource_desc bgra = resource;
    bgra.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    assert(classify(&bgra, sizeof(bgra)) ==
        (OSVGPU_INTERNAL_BGRA_SRGB_ARRAY ? user_pages : rejected));
    bgra.pitch += 64;
    assert(classify(&bgra, sizeof(bgra)) == rejected);
    bgra.pitch -= 64;
    bgra.allocation_bytes += PAGE_SIZE;
    assert(classify(&bgra, sizeof(bgra)) == rejected);
    bgra.allocation_bytes -= PAGE_SIZE;
    bgra.shared_format = OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
    assert(classify(&bgra, sizeof(bgra)) == rejected);
    resource.allocation_bytes = 2 * PAGE_SIZE;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes = PAGE_SIZE;
    resource.user_address = UINT64_MAX - PAGE_SIZE + 1;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.user_address = PAGE_SIZE;
    resource.version = OSVGPU_UMD_RESOURCE_VERSION;
    resource.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
    assert(classify(&resource, sizeof(resource)) == user_pages);
    /* BGRA8 4x needs the 4x qualification switch (card #140); no other
     * format has 4x colour storage. */
    resource.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    assert(classify(&resource, sizeof(resource)) ==
        (OSVGPU_INTERNAL_RGBA8_4X ? user_pages : rejected));
    resource.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.format = rgba;
    resource.flags = OSVGPU_UMD_RESOURCE_DEPTH;
    resource.format = OSVGPU_DXGI_FORMAT_D32_FLOAT;
    assert(classify(&resource, sizeof(resource)) == user_pages);

    struct osvgpu_mip_level depth_layout;
    assert(!osvgpu_d24s8_4x_layout_make(800, 600, &depth_layout));
    resource.width = 800;
    resource.height = 600;
    resource.pitch = depth_layout.row_bytes;
    resource.allocation_bytes = depth_layout.bytes;
    resource.format = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    resource.flags = OSVGPU_UMD_RESOURCE_D24S8_4X;
    assert(classify(&resource, sizeof(resource)) == user_pages);
    struct backing_test_allocation backing = {resource};
    uint32_t kind;
    ULONG alignment;
    assert(!backing_kind(&backing, &kind, &alignment));
    assert(kind == OSVGPU_PTE_KIND_S8Z24 && alignment == PAGE_SIZE);
    resource.flags |= OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB;
    assert(classify(&resource, sizeof(resource)) == rejected);

    resource.format = OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB;
    resource.width = resource.height = 824;
    resource.pitch = 1792;
    resource.allocation_bytes = 372736;
    resource.flags = OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(classify(&resource, sizeof(resource)) == user_pages);
    resource.pitch = 3328;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch = 1792;
    resource.allocation_bytes -= PAGE_SIZE;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes += PAGE_SIZE;
    resource.flags ^= OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | OSVGPU_UMD_RESOURCE_LINEAR_BC3;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.width = resource.height = 1024;
    resource.pitch = 2048;
    resource.allocation_bytes = 704512;
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB | (11u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(classify(&resource, sizeof(resource)) ==
        (OSVGPU_BC1_MIP_SAMPLE_BUILD ? user_pages : rejected));
    backing.desc = resource;
    if (OSVGPU_BC1_MIP_SAMPLE_BUILD) {
        assert(!backing_kind(&backing, &kind, &alignment));
        assert(kind == OSVGPU_PTE_KIND_GENERIC_MEMORY && alignment == 8192);
    } else {
        assert(backing_kind(&backing, &kind, &alignment) == STATUS_INVALID_PARAMETER);
    }
    resource.allocation_bytes += PAGE_SIZE;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes -= PAGE_SIZE;
    resource.pitch += 64;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch -= 64;
    resource.flags |= OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.flags ^= OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | OSVGPU_UMD_RESOURCE_D24S8_4X;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB | (11u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    resource.format = OSVGPU_DXGI_FORMAT_BC3_UNORM;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_LINEAR_BC3 | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    resource.format = OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB;
    resource.width = resource.height = 256;
    resource.pitch = 1024;
    resource.allocation_bytes = 65536;
    assert(classify(&resource, sizeof(resource)) == user_pages);
    resource.pitch = 256;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch = 1024;
    resource.allocation_bytes -= PAGE_SIZE;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes += PAGE_SIZE;
    resource.flags += 1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_BC3 | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(classify(&resource, sizeof(resource)) == rejected);

    resource.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    resource.format = OSVGPU_DXGI_FORMAT_RG32_FLOAT;
    resource.width = resource.height = 1024;
    resource.pitch = 8192;
    resource.allocation_bytes = OSVGPU_RG32_ARRAY_MAX_BYTES;
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
    assert(classify(&resource, sizeof(resource)) ==
        (OSVGPU_INTERNAL_RG32_ARRAY_STORAGE ? user_pages : rejected));
    resource.allocation_bytes -= PAGE_SIZE;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes += 2 * PAGE_SIZE;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes = OSVGPU_RG32_ARRAY_MAX_BYTES;
    resource.pitch = 4096;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch = 8192;
    resource.user_address = 0;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.user_address = PAGE_SIZE;
    resource.version = OSVGPU_UMD_RESOURCE_VERSION;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes = PAGE_SIZE;

    resource.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    resource.format = 0;
    resource.height = 1;
    resource.width = resource.pitch = 144;
    assert(classify(&resource, sizeof(resource)) == user_pages);
    resource.user_address = 0;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.user_address = PAGE_SIZE + 1;
    assert(classify(&resource, sizeof(resource)) == rejected);
    assert(classify(NULL, sizeof(resource)) == rejected);

    const UINT stages[] = {OSVGPU_SHADER_VERTEX, OSVGPU_SHADER_GEOMETRY, OSVGPU_SHADER_PIXEL};
    struct osvgpu_qualify_program_upload program = {
        .magic = OSVGPU_QUALIFY_PROGRAM_MAGIC, .gprs = 16
    };
    uint32_t sph[32] = {0}, code[4] = {0};
    size_t used;
    assert(osvgpu_shader_image_pack(sph, code, sizeof(code),
        program.image, sizeof(program.image), &used) == 0);
    program.image_bytes = (UINT)used;
    for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); ++i) {
        program.stage = stages[i];
        assert(classify(&program, offsetof(struct osvgpu_qualify_program_upload, image) +
                                  program.image_bytes) == rejected);
        /* The current tag overlaps PRIMARY. At that exact length the
         * program stage and GPR count occupy the version and size fields. */
        osvgpu_wddm_primary_desc truncated;
        memcpy(&truncated, &program, sizeof(truncated));
        assert(classify(&truncated, sizeof(truncated)) == rejected);
    }
}
""" + r"""
/* Colour target admission through the same block. A linear RGBA8 target keeps
 * the ordinary 16 MiB (4096 pages) unless the large render switch and the large
 * backing switch are both on. Then it reaches 64 MiB, up to 4096 on each axis. */
static void test_render_target_admission(void)
{
    const int large_buffer = OSVGPU_INTERNAL_LARGE_IMAGE_BACKING;
    const int large_render = OSVGPU_LARGE_RENDER_TARGET_ENABLED;
    const enum backing large_target = large_render ? user_pages : rejected;
    const UINT MiB = 1024u * 1024u;
    osvgpu_umd_resource_desc target = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(target), .width = 4096, .height = 1024, .pitch = 16384,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        .allocation_bytes = 16 * MiB, .user_address = PAGE_SIZE
    };
    assert(OSVGPU_RESOURCE_MAX_BYTES == 16 * MiB);
    assert(classify(&target, sizeof(target)) == user_pages);
    /* One row past the ordinary limit. */
    target.height = 1025;
    target.allocation_bytes = 16 * MiB + 4 * PAGE_SIZE;
    assert(classify(&target, sizeof(target)) == large_target);
    /* The whole 4096x4096 target. */
    target.height = 4096;
    target.allocation_bytes = 64 * MiB;
    assert(classify(&target, sizeof(target)) == large_target);
    target.allocation_bytes += PAGE_SIZE;
    assert(classify(&target, sizeof(target)) == rejected);
    /* Past either axis, although under 64 MiB. */
    target.width = 4097;
    target.height = 1025;
    target.pitch = 16448;
    target.allocation_bytes = 4117 * PAGE_SIZE;
    assert(classify(&target, sizeof(target)) == rejected);
    target.width = 1025;
    target.height = 4097;
    target.pitch = 4160;
    target.allocation_bytes = 4162 * PAGE_SIZE;
    assert(classify(&target, sizeof(target)) == rejected);
    /* Only RGBA8: the same large shape in another 4-byte format is refused. */
    target.width = 4096;
    target.height = 1024;
    target.pitch = 16384;
    target.allocation_bytes = 16 * MiB;
    target.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    assert(classify(&target, sizeof(target)) == user_pages);
    target.height = 4096;
    target.allocation_bytes = 64 * MiB;
    assert(classify(&target, sizeof(target)) == rejected);
    /* Pages the miniport would allocate itself keep the ordinary limit. */
    osvgpu_wddm_primary_desc surface = {
        .magic = OSVGPU_WDDM_STANDARD_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(surface), .width = 4096, .height = 4096, .pitch = 16384,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM
    };
    assert(classify(&surface, sizeof(surface)) == rejected);
    /* Buffers follow the large backing switch alone. */
    osvgpu_umd_resource_desc buffer = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(buffer), .width = 64 * MiB, .height = 1, .pitch = 64 * MiB,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = 64 * MiB,
        .user_address = PAGE_SIZE
    };
    assert(classify(&buffer, sizeof(buffer)) == (large_buffer ? user_pages : rejected));
    /* What the memory registration step after admission can carry. */
    assert(!large_render || (OSVGPU_TRANSPORT_MAX_BYTES >= 64 * MiB &&
        OSVGPU_RESOURCE_PFN_TABLES * OSVGPU_PFN_TABLE_ENTRIES >= 64 * MiB / PAGE_SIZE));
}
""" + r"""
/* Compile the production GS branch with the public build setting. */
#define OSVGPU_INTERNAL_GEOMETRY_DRAW 0
#define OSVGPU_DRAW_REJECTION() (-1)
typedef struct program_allocation osvgpu_umd_shader;
struct draw_device {
    osvgpu_umd_shader *shaders[3];
};

static int public_geometry_gate(const struct draw_device *device)
{
""" + geometry_gate + r"""
    return 0;
}
"""
    fixture += (ROOT / "tests/test_wddm_program_storage.inc").read_text()
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "allocation_formats.c"
        exe = source.with_suffix("")
        source.write_text(fixture)
        (source.parent / "triangle_inputs.h").write_text(inputs)
        cc = shlex.split(os.environ.get("CC", "cc"))
        for opt in (0, 1):
            subprocess.run(cc + [f"-DOSVGPU_INTERNAL_RG32_ARRAY_STORAGE={opt}",
                             f"-DOSVGPU_INTERNAL_BC1_SRGB_SAMPLE={opt}",
                             f"-DOSVGPU_INTERNAL_BC1_SRGB_MIP_SAMPLE={opt}",
                             f"-DOSVGPU_INTERNAL_BGRA_SRGB_ARRAY={opt}",
                             f"-DOSVGPU_INTERNAL_RGBA8_4X={opt}",
                             "-std=c11", "-Wall", "-Wextra", "-Werror",
                             "-I", str(ROOT / "include"), str(source),
                             str(ROOT / "src/shader.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
        # Every combination of the large backing and large render switches.
        for backing, render in ((0, 0), (1, 0), (0, 1), (1, 1)):
            subprocess.run(cc + [f"-DOSVGPU_INTERNAL_LARGE_IMAGE_BACKING={backing}",
                             f"-DOSVGPU_INTERNAL_LARGE_RENDER_TARGET={render}",
                             "-std=c11", "-Wall", "-Wextra", "-Werror",
                             "-I", str(ROOT / "include"), str(source),
                             str(ROOT / "src/shader.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
            print(f"render-target admission: large backing {backing}, large render {render}: ok",
                  flush=True)
    print("WDDM allocation formats and modeled PROGRAM storage passed")
    if args.triangle is not None:
        print("VS/GS/PS copies match verified SPH/code bytes and have zero page padding")


if __name__ == "__main__":
    main()
