#!/usr/bin/env python3
"""Run the real pre-MDL format checks and the proposed PROGRAM fixture."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def main():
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

typedef uint32_t ULONG, UINT;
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
    resource.pitch = 64;
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(classify(&resource, sizeof(resource)) == user_pages);
    resource.flags |= 0x10000u;
    assert(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
    assert(classify(&resource, sizeof(resource)) == user_pages);
    resource.flags = OSVGPU_UMD_RESOURCE_DEPTH;
    resource.format = OSVGPU_DXGI_FORMAT_D32_FLOAT;
    assert(classify(&resource, sizeof(resource)) == user_pages);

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
""" + (ROOT / "tests/test_wddm_program_storage.inc").read_text()
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "allocation_formats.c"
        exe = source.with_suffix("")
        source.write_text(fixture)
        cc = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror",
                             "-I", str(ROOT / "include"), str(source),
                             str(ROOT / "src/shader.c"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("WDDM allocation formats and modeled PROGRAM storage passed")


if __name__ == "__main__":
    main()
