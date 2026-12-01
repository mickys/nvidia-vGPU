/* SPDX-License-Identifier: MIT */
/* The texture header of a B8G8R8X8 view of a linear BGRA8 surface (card #269),
 * which both drivers build with OSVGPU_INTERNAL_D3D9_HAL=1: DWM reads a D3D9
 * flip chain's X8R8G8B8 back buffer this way. The miniport accepts a sampled
 * view only where this header function does. */
#define OSVGPU_INTERNAL_D3D9_HAL 1
#include "osvgpu/texture.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    const struct osvgpu_draw_allocation bgra = {
        .gpu_va = 0x200000, .bytes = 1280 * 240, .width = 320, .height = 240, .pitch = 1280,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM};
    struct osvgpu_draw_allocation bgrx = bgra;
    bgrx.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    const struct osvgpu_buffer_view opaque = {OSVGPU_DXGI_FORMAT_BGRX8_UNORM, 0, 0};
    uint32_t viewed[8], wanted[8], plain[8];
    assert(!osvgpu_resource_view_header(&bgra, &opaque, viewed));
    assert(!osvgpu_texture_header(&bgrx, wanted) && !osvgpu_texture_header(&bgra, plain));
    assert(!memcmp(viewed, wanted, sizeof(viewed)));
    /* The BGRA8 header with the alpha source "one" (7) for the A component (5). */
    assert((viewed[0] ^ plain[0]) == (7u ^ 5u) << 28 &&
        !memcmp(viewed + 1, plain + 1, sizeof(viewed) - sizeof(viewed[0])));

    struct osvgpu_draw_allocation other = bgra;
    other.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    assert(osvgpu_resource_view_header(&other, &opaque, viewed));
    other = bgra;
    other.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(osvgpu_resource_view_header(&other, &opaque, viewed));
    const struct osvgpu_buffer_view refused[] = {
        {OSVGPU_DXGI_FORMAT_BGRX8_SRGB, 0, 0}, {OSVGPU_DXGI_FORMAT_BGRX8_UNORM, 1, 0},
        {OSVGPU_DXGI_FORMAT_BGRX8_UNORM, 0, 1}};
    for (unsigned i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i)
        assert(osvgpu_resource_view_header(&bgra, &refused[i], viewed));
    /* A short allocation is refused as for the plain header. */
    other = bgra;
    other.bytes = 1280 * 239;
    assert(osvgpu_resource_view_header(&other, &opaque, viewed));
    puts("BGRX8 view of a linear BGRA8 surface: header and refusals PASS");
    return 0;
}
