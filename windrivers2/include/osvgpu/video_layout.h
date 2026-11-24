/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_VIDEO_LAYOUT_H
#define OSVGPU_VIDEO_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum osvgpu_video_format {
    OSVGPU_VIDEO_NV12,
    OSVGPU_VIDEO_P010,
};

struct osvgpu_video_layout {
    size_t row_bytes;
    size_t row_pitch;
    size_t luma_rows;
    size_t chroma_rows;
    size_t chroma_offset;
    size_t size;
};

/* Linear 4:2:0 with a common byte pitch and interleaved U,V. P010 stores
 * each component in the high ten bits of a 16-bit word. A zero pitch
 * requests tight packing. Dimensions are the even allocation dimensions. */
static inline bool osvgpu_video_layout_init(struct osvgpu_video_layout *layout,
                                            enum osvgpu_video_format format,
                                            size_t width, size_t height, size_t pitch)
{
    size_t component_bytes;
    switch (format) {
    case OSVGPU_VIDEO_NV12: component_bytes = 1; break;
    case OSVGPU_VIDEO_P010: component_bytes = 2; break;
    default: return false;
    }

    if (!width || !height || width % 2 || height % 2 ||
        width > SIZE_MAX / component_bytes || height > SIZE_MAX - height / 2)
        return false;

    const size_t row_bytes = width * component_bytes;
    const size_t rows = height + height / 2;
    if (!pitch)
        pitch = row_bytes;
    if (pitch < row_bytes || pitch % component_bytes || pitch > SIZE_MAX / rows)
        return false;

    *layout = (struct osvgpu_video_layout){
        .row_bytes = row_bytes,
        .row_pitch = pitch,
        .luma_rows = height,
        .chroma_rows = height / 2,
        .chroma_offset = pitch * height,
        .size = pitch * rows,
    };
    return true;
}

/* MFT stream alignment is a byte boundary. The MF aligned allocator
 * takes the exact boundary-minus-one mask. */
static inline bool osvgpu_nv12_output_buffer(size_t width, size_t height, int32_t pitch,
                                              uint32_t minimum, uint32_t alignment,
                                              uint32_t *capacity, uint32_t *alignment_mask)
{
    struct osvgpu_video_layout layout;
    if (pitch <= 0 ||
        !osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, width, height, (size_t)pitch) ||
        layout.size > UINT32_MAX || alignment > 8192 || (alignment & (alignment - 1)))
        return false;

    *capacity = layout.size > minimum ? (uint32_t)layout.size : minimum;
    *alignment_mask = alignment ? alignment - 1 : 0;
    return true;
}

/* Score the visible luma only after bounding both NV12 planes. Trailing
 * padding after the last UV row is optional. */
static inline bool osvgpu_nv12_luma_error(struct osvgpu_video_layout *layout,
                                         const uint8_t *pixels, size_t length, ptrdiff_t pitch,
                                         size_t width, size_t height, const uint8_t *source,
                                         size_t visible_width, size_t visible_height, double *error)
{
    if (pitch <= 0 || !visible_width || !visible_height ||
        visible_width > width || visible_height > height ||
        !osvgpu_video_layout_init(layout, OSVGPU_VIDEO_NV12, width, height, (size_t)pitch) ||
        length < layout->size - layout->row_pitch + layout->row_bytes)
        return false;

    double sum = 0;
    for (size_t y = 0; y < visible_height; y++)
        for (size_t x = 0; x < visible_width; x++) {
            const int delta = pixels[y * layout->row_pitch + x] - source[y * visible_width + x];
            sum += (double)delta * delta;
        }
    *error = sum;
    return true;
}

#endif
