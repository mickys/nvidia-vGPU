#ifndef OSVGPU_RGBA8_4X_RESOLVE_INTERNAL_H
#define OSVGPU_RGBA8_4X_RESOLVE_INTERNAL_H

#include "osvgpu/spirv_graphics.h"
#include "osvgpu/texture.h"

#define OSVGPU_RGBA8_4X_RESOLVE_TIC 128u
#define OSVGPU_C997_RESOLVE_MAX_DWORDS (OSVGPU_C997_DRAW_MAX_DWORDS + 20u)

/* Copy this image to one dedicated, page-aligned GPU allocation. Each program
 * begins with its 128-byte SPH. The pool layout matches the existing C997 bind. */
struct osvgpu_rgba8_4x_resolve_storage {
    uint8_t vs[4096], ps[4096];
    uint32_t vertices[3][4];
    uint8_t vertex_padding[256 - sizeof(uint32_t[3][4])];
    int32_t source_delta[2];
    uint8_t cb0_padding[4096 - 256 - sizeof(int32_t[2])];
    struct osvgpu_texture_pools pools;
    uint8_t pool_padding[12288 - sizeof(struct osvgpu_texture_pools)];
};

/* Render prepares the stream and a compact upload snapshot. Only the
 * scheduler head may expand that snapshot into the shared GPU backing. */
int osvgpu_encode_c997_rgba8_4x_resolve_push(const void *packet, size_t bytes,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint64_t write_mask, uint64_t storage_va,
    struct osvgpu_rgba8_4x_resolve_state *,
    uint32_t *push, size_t capacity, size_t *written);

#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
void osvgpu_write_rgba8_4x_resolve_storage(
    struct osvgpu_rgba8_4x_resolve_storage *,
    const struct osvgpu_rgba8_4x_resolve_state *);
#endif

/* Kernel-only preparation. The packet supplies the rectangle, and the
 * scheduler views supply the image VAs. storage_va is a KMD-owned VA.
 * CPU output buffers must be separate from all inputs and from each other.
 * The caller owns upload visibility, scheduling and retirement. Keep both
 * image references and the uploaded storage pinned through verified
 * retirement, including when immediate submission status is indeterminate. */
int osvgpu_encode_c997_rgba8_4x_resolve(const void *packet, size_t bytes,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint64_t write_mask, uint64_t storage_va,
    struct osvgpu_rgba8_4x_resolve_storage *storage,
    uint32_t *push, size_t capacity, size_t *written);

#endif
