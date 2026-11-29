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


def check_backing(kmd):
    """Run the miniport's own backing code for a section-backed description."""
    create = kmd[kmd.index("static NTSTATUS osvgpu_wddm_create_allocation_impl("):]
    backing = create[create.index("    if (section_backed)\n        owns_backing_pages = TRUE;"):
                     create.index("    if (args->Flags.Resource) {")]
    flags = "\n".join(re.findall(
        r"^    allocation_info->FlagsWddm2\.(?:ExistingSysMem|Cached) = [^\n]+;$",
        create, re.MULTILINE))
    assert flags.count(";") == 2, flags
    # Both paging operations must treat section-backed like standard surfaces,
    # which is what binds VidMm's pages to the allocation.
    assert kmd.count("(allocation->is_standard || allocation->section_backed)") == 2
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--triangle", type=Path, help="directory with verified VS/GS/PS SPH and code")
    args = parser.parse_args()
    inputs = triangle_source(args.triangle)
    kmd = (ROOT / "src/kmd/wddm.c").read_text()
    check_backing(kmd)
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
