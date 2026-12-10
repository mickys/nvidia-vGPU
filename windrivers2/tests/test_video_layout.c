/* SPDX-License-Identifier: MIT */
#include "osvgpu/video_layout.h"

#include <assert.h>
#include <stdio.h>

static void test_output_buffer(void)
{
    uint32_t capacity, mask;
    assert(osvgpu_nv12_output_buffer(4, 4, 4, 0, 0, &capacity, &mask));
    assert(capacity == 24 && mask == 0);
    assert(osvgpu_nv12_output_buffer(4, 4, 4, 1, 1, &capacity, &mask));
    assert(capacity == 24 && mask == 0);
    assert(osvgpu_nv12_output_buffer(4, 4, 6, 35, 16, &capacity, &mask));
    assert(capacity == 36 && mask == 15);
    assert(osvgpu_nv12_output_buffer(4, 4, 6, 64, 512, &capacity, &mask));
    assert(capacity == 64 && mask == 511);
    const uint32_t supported[] = {1024, 2048, 4096, 8192};
    for (size_t i = 0; i < sizeof supported / sizeof supported[0]; i++) {
        assert(osvgpu_nv12_output_buffer(4, 4, 4, 24, supported[i], &capacity, &mask));
        assert(capacity == 24 && mask == supported[i] - 1);
    }
    assert(!osvgpu_nv12_output_buffer(4, 4, 4, 24, 15, &capacity, &mask));
    assert(!osvgpu_nv12_output_buffer(4, 4, 4, 24, 8191, &capacity, &mask));
    assert(!osvgpu_nv12_output_buffer(4, 4, 4, 24, 16384, &capacity, &mask));
    assert(!osvgpu_nv12_output_buffer(4, 4, 0, 24, 0, &capacity, &mask));
    assert(!osvgpu_nv12_output_buffer(4, 4, -4, 24, 0, &capacity, &mask));
    assert(!osvgpu_nv12_output_buffer(4, 4, 3, 24, 0, &capacity, &mask));
    assert(!osvgpu_nv12_output_buffer(4, 4, INT32_MAX, 0, 0, &capacity, &mask));
}

static void test_decoded_nv12(void)
{
    enum { width = 4, height = 4, negotiated_default_pitch = 4, actual_pitch = 6 };
    const uint8_t source[] = {10, 11, 20, 21, 30, 31, 40, 41};
    const uint8_t packed[] = {
        10, 11, 0, 0, 20, 21, 0, 0, 30, 31, 0, 0, 40, 41, 0, 0,
        128, 128, 128, 128, 128, 128, 128, 128,
    };
    const uint8_t padded[] = {
        10, 11, 0, 0, 255, 255,
        22, 21, 0, 0, 255, 255,
        30, 31, 0, 0, 255, 255,
        40, 41, 0, 0, 255, 255,
        128, 128, 128, 128, 255, 255,
        128, 128, 128, 128,
    };
    struct osvgpu_video_layout layout;
    double error;

    assert(osvgpu_nv12_luma_error(&layout, packed, sizeof packed, width,
                                  width, height, source, 2, height, &error));
    assert(error == 0);
    assert(!osvgpu_nv12_luma_error(&layout, packed, sizeof packed - 1, width,
                                   width, height, source, 2, height, &error));
    assert(osvgpu_nv12_luma_error(&layout, padded, sizeof padded, actual_pitch,
                                  width, height, source, 2, height, &error));
    assert(layout.chroma_offset == 24 && error == 4);
    assert(osvgpu_nv12_luma_error(&layout, padded, sizeof padded, negotiated_default_pitch,
                                  width, height, source, 2, height, &error));
    assert(error != 4);
    assert(!osvgpu_nv12_luma_error(&layout, padded, sizeof padded - 1, actual_pitch,
                                   width, height, source, 2, height, &error));
    assert(!osvgpu_nv12_luma_error(&layout, padded, 24, actual_pitch,
                                   width, height, source, 2, height, &error));
    assert(!osvgpu_nv12_luma_error(&layout, padded, sizeof padded, -actual_pitch,
                                   width, height, source, 2, height, &error));
}

#include <stdlib.h>
#include <string.h>
#include "video_processor_pixels.inc"

int main(void)
{
    struct osvgpu_video_layout layout;

    /* Tight 1080p NV12 and a 256-byte-aligned upload of the same frame. */
    assert(osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 1920, 1080, 0));
    assert(layout.row_bytes == 1920 && layout.row_pitch == 1920);
    assert(layout.luma_rows == 1080 && layout.chroma_rows == 540);
    assert(layout.chroma_offset == 2073600 && layout.size == 3110400);
    assert(osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 1920, 1080, 2048));
    assert(layout.row_bytes == 1920 && layout.row_pitch == 2048);
    assert(layout.chroma_offset == 2211840 && layout.size == 3317760);

    /* P010 retains one interleaved UV row per two Y rows at twice the
     * active byte width. The word pairs below are little-endian. */
    assert(osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_P010, 2, 2, 8));
    assert(layout.row_bytes == 4 && layout.row_pitch == 8);
    assert(layout.luma_rows == 2 && layout.chroma_rows == 1);
    assert(layout.chroma_offset == 16 && layout.size == 24);
    const uint8_t p010[] = {
        0x00, 0x10, 0x00, 0xeb, 0, 0, 0, 0,
        0x00, 0x10, 0x00, 0xeb, 0, 0, 0, 0,
        0x00, 0x80, 0x00, 0xf0, 0, 0, 0, 0,
    };
    assert(layout.size == sizeof p010);
    const uint8_t *uv = p010 + layout.chroma_offset;
    assert(((uv[0] | uv[1] << 8) >> 6) == 512);
    assert(((uv[2] | uv[3] << 8) >> 6) == 960);

    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 0, 2, 0));
    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 3, 2, 0));
    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 2, 3, 0));
    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 4, 2, 3));
    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_P010, 2, 2, 5));
    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_P010, SIZE_MAX - 1, 2, 0));
    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 2, SIZE_MAX - 1, 0));
    assert(!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, 2, 2, SIZE_MAX));
    assert(!osvgpu_video_layout_init(&layout, (enum osvgpu_video_format)-1, 2, 2, 0));

    test_processor_pixels();
    test_output_buffer();
    test_decoded_nv12();
    puts("video layout fixtures passed");
    return 0;
}
