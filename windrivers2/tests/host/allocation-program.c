/* SPDX-License-Identifier: MIT */
/* The legacy PROGRAM storage model and the real UMD upload wire declaration
 * and public geometry branch. PROGRAM remains rejected by the KMD parser. */
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include "osvgpu/shader.h"
#include "osvgpu/spirv_graphics.h"
#define PAGE_SIZE 4096u
typedef uint32_t UINT;
typedef unsigned char BYTE;

/* Fake NTSTATUS for an invalid allocation descriptor. */
static const int32_t rejected = (int32_t)0xc000000du;
int32_t classify_program_base(void *data, size_t bytes);
int32_t classify_program_optional(void *data, size_t bytes);
int32_t classify_program_backing(void *data, size_t bytes);
int32_t classify_program_render(void *data, size_t bytes);
int32_t classify_program_large(void *data, size_t bytes);

static int32_t classify(void *data, size_t bytes)
{
    static int32_t (*const classify_variant[])(void *, size_t) = {
        classify_program_base, classify_program_optional, classify_program_backing,
        classify_program_render, classify_program_large,
    };
    for (size_t i = 0; i < sizeof(classify_variant) / sizeof(*classify_variant); ++i) {
        const int32_t status = classify_variant[i](data, bytes);
        if (status != rejected)
            return status;
    }
    return rejected;
}

#include "allocation-upload.inc"

#define OSVGPU_INTERNAL_GEOMETRY_DRAW 0
#define OSVGPU_DRAW_REJECTION() (-1)
typedef struct program_allocation osvgpu_umd_shader;
struct draw_device {
    osvgpu_umd_shader *shaders[3];
    void *stream_outputs[1];
};

/* This fixture supplies opaque PROGRAM allocations without any GS bytecode. */
static int osvgpu_direct_triangle_link(const struct draw_device *d, const osvgpu_umd_shader *s)
{ (void)d; (void)s; return 0; }

static int public_geometry_gate(const struct draw_device *device)
{
#include "allocation-geometry.inc"
    return 0;
}

#include "allocation-program-body.inc"

void allocation_program_case(void)
{
    test_malformed_uploads();
    test_program_lifetime();
    test_partial_program_set();
}
