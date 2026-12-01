/* SPDX-License-Identifier: MIT */
/* The framebuffer copy's per-pixel loops (osvgpu_wddm_stretch.c), against a
 * reference that works one channel at a time. Every row is an allocation of
 * its exact size, so that AddressSanitizer sees a read or write outside it. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/kmd/osvgpu_wddm_stretch.c"

static unsigned int random_pixel(void)
{
    static unsigned long long state = 0x9e3779b97f4a7c15ull;
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (unsigned int)state;
}

static unsigned int channel(unsigned int pixel, unsigned int index)
{
    return (pixel >> (8u * index)) & 0xffu;
}

static unsigned int reference(const unsigned int *top,
    const unsigned int *bottom, unsigned int column, unsigned int out_width,
    unsigned int width, unsigned int weight_y)
{
    const unsigned long long step = ((unsigned long long)width << 16) / out_width;
    /* The output pixel's centre, minus half a source pixel. */
    long long x = (long long)(step * column + step / 2) - 32768;
    if (x < 0)
        x = 0;
    if (x > (long long)(width - 1) * 65536)
        x = (long long)(width - 1) * 65536;
    const unsigned int left = (unsigned int)(x / 65536);
    const unsigned int right = left + 1 < width ? left + 1 : left;
    const unsigned int weight_x = (unsigned int)(x / 256) % 256;
    unsigned int result = 0, i;
    for (i = 0; i < 3; ++i) { /* the fourth byte comes out as zero */
        const unsigned int upper = (channel(top[left], i) * (256 - weight_x) +
            channel(top[right], i) * weight_x) / 256;
        const unsigned int lower = (channel(bottom[left], i) * (256 - weight_x) +
            channel(bottom[right], i) * weight_x) / 256;
        result |= ((upper * (256 - weight_y) + lower * weight_y) / 256) << (8 * i);
    }
    return result;
}

static void check_row(unsigned int width, unsigned int out_width,
    unsigned int weight_y)
{
    unsigned int *top = malloc(width * 4u), *bottom = malloc(width * 4u);
    unsigned int *line = malloc(out_width * 4u);
    unsigned int i;
    assert(top && bottom && line);
    for (i = 0; i < width; ++i) {
        top[i] = random_pixel();
        bottom[i] = random_pixel();
    }
    /* Both extremes at the edges. */
    top[0] = bottom[width - 1] = 0xffffffffu;
    osvgpu_wddm_stretch_row(line, top, bottom, out_width, width,
        (unsigned int)(((unsigned long long)width << 16) / out_width), weight_y);
    for (i = 0; i < out_width; ++i)
        assert(line[i] == reference(top, bottom, i, out_width, width, weight_y));
    free(top);
    free(bottom);
    free(line);
}

int main(void)
{
    static const unsigned int sizes[] = {1, 2, 3, 7, 640, 800, 1024, 1279,
        1280, 1281, 1366, 1920, 2560, 8192};
    static const unsigned int weights[] = {0, 1, 127, 128, 255};
    const unsigned int count = sizeof(sizes) / sizeof(sizes[0]);
    unsigned int from, to, w, rows = 0, i;
    for (from = 0; from < count; ++from)
        for (to = 0; to < count; ++to)
            for (w = 0; w < sizeof(weights) / sizeof(weights[0]); ++w, ++rows)
                check_row(sizes[from], sizes[to], weights[w]);

    /* The position stays inside the source at both ends. */
    assert(osvgpu_wddm_stretch_position(0, 0x8000u, 640) == 0);
    assert(osvgpu_wddm_stretch_position(0, 0x20000u, 2560) == 0x8000u);
    assert(osvgpu_wddm_stretch_position(1279, 0x8000u, 640) == 639u << 16);
    assert(osvgpu_wddm_stretch_position(8191, 0x10000u, 8192) == 8191u << 16);

    unsigned int *a = malloc(1280 * 4u), *b = malloc(1280 * 4u);
    assert(a && b);
    for (i = 0; i < 1280; ++i)
        b[i] = (a[i] = random_pixel()) ^ 0xff000000u;
    assert(!osvgpu_wddm_rows_differ(a, b, 1280));
    assert(!osvgpu_wddm_rows_differ(a, b, 0));
    for (i = 0; i < 24; ++i) {
        b[1279] ^= 1u << i;
        assert(osvgpu_wddm_rows_differ(a, b, 1280));
        assert(!osvgpu_wddm_rows_differ(a, b, 1279));
        b[1279] ^= 1u << i;
    }
    /* The difference count and its columns; the top byte does not count, and
     * equal rows leave the columns alone. */
    unsigned int left = 7, right = 9;
    assert(!osvgpu_wddm_row_difference(a, b, 1280, &left, &right) &&
           left == 7 && right == 9);
    b[500] ^= 1u;
    assert(osvgpu_wddm_row_difference(a, b, 1280, &left, &right) == 1 &&
           left == 500 && right == 500);
    b[1279] ^= 0x00800000u;
    b[3] ^= 0x00000100u;
    assert(osvgpu_wddm_row_difference(a, b, 1280, &left, &right) == 3 &&
           left == 3 && right == 1279);
    assert(osvgpu_wddm_row_difference(a, b, 1279, &left, &right) == 2 &&
           left == 3 && right == 500);
    free(a);
    free(b);
    printf("framebuffer stretch rows: %u size and weight cases equal the "
           "per-channel reference PASS\n", rows);
    return 0;
}
