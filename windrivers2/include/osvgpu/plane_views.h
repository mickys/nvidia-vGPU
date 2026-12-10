#ifndef OSVGPU_PLANE_VIEWS_H
#define OSVGPU_PLANE_VIEWS_H
#include <stdint.h>
/* DXGI formats shared by the DDI and packet validator. */
static inline unsigned osvgpu_planar(unsigned f) { return f == 103 || f == 104; }
static inline unsigned osvgpu_plane_view_format(unsigned f)
{
    switch (f) {
    case 103: return 61; /* NV12 -> R8 */
    case 104: return 56; /* P010 -> R16 */
    case 100: return 30; /* AYUV -> RGBA8_UINT */
    case 101: return 25; /* Y410 -> RGB10A2_UINT */
    default: return f;
    }
}
static inline unsigned osvgpu_plane_bpp(unsigned f)
{
    switch (f) {
    case 61: return 1;                 /* R8 */
    case 49: case 56: case 57: return 2; /* RG8, R16_UNORM/UINT */
    case 25: case 30: case 35: return 4; /* RGB10A2_UINT, RGBA8_UINT, RG16 */
    default: return 0;
    }
}
struct osvgpu_plane_span { unsigned width, height, pitch, offset, bytes, total; };
static inline int osvgpu_plane_span(unsigned parent, unsigned view, unsigned w,
    unsigned h, struct osvgpu_plane_span *s)
{
    const unsigned planar = osvgpu_planar(parent);
    const unsigned first = osvgpu_plane_view_format(parent), uv = parent == 103 ? 49 : 35;
    if (!w || !h || w > 8192 || h > 8192 ||
        (planar ? (((w | h) & 1) || (view != first && view != uv)) :
         (first != view || !osvgpu_plane_bpp(view)))) return 0;
    unsigned align = 128;
    while (planar && ((align * h) & 4095)) align *= 2;
    const unsigned pitch = (w * osvgpu_plane_bpp(first) + align - 1) & ~(align - 1);
    const uint64_t luma = (uint64_t)pitch * h;
    const uint64_t bytes = (luma + (planar ? luma / 2 : 0) + 4095) & ~UINT64_C(4095);
    if (bytes > 16u * 1024 * 1024) return 0;
    const unsigned chroma = planar && view == uv;
    s->width = w >> chroma;
    s->height = h >> chroma;
    s->pitch = pitch;
    s->offset = chroma ? (unsigned)luma : 0;
    s->total = (unsigned)bytes;
    s->bytes = planar && !chroma ? (unsigned)luma : s->total - s->offset;
    return 1;
}
#endif
