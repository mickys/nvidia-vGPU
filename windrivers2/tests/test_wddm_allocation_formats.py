#!/usr/bin/env python3
"""Run the real pre-MDL format checks and the proposed PROGRAM fixture."""

import argparse
import hashlib
import os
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--triangle", type=Path, help="directory with verified VS/GS/PS SPH and code")
    args = parser.parse_args()
    inputs = triangle_source(args.triangle)
    kmd = (ROOT / "src/kmd/wddm.c").read_text()
    create = kmd[kmd.index("static NTSTATUS APIENTRY osvgpu_wddm_create_allocation("):]
    validation = create[create.index("    if (allocation_info->pPrivateDriverData != NULL"):
                        create.index("    if (owns_backing_pages) {")]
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

""" + upload + r"""
enum backing { rejected = STATUS_INVALID_PARAMETER, user_pages, driver_pages };

static enum backing classify(void *data, size_t bytes)
{
    struct {
        void *pPrivateDriverData;
        size_t PrivateDriverDataSize;
    } info = {data, bytes}, *allocation_info = &info;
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
            subprocess.run(cc + [f"-DOSVGPU_INTERNAL_RG32_ARRAY_STORAGE={opt}", "-std=c11", "-Wall", "-Wextra", "-Werror",
                             "-I", str(ROOT / "include"), str(source),
                             str(ROOT / "src/shader.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
    print("WDDM allocation formats and modeled PROGRAM storage passed")
    if args.triangle is not None:
        print("VS/GS/PS copies match verified SPH/code bytes and have zero page padding")


if __name__ == "__main__":
    main()
