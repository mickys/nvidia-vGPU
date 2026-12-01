/* SPDX-License-Identifier: MIT */
/* The framebuffer copy's per-pixel loops (osvgpu_wddm_post.inc). The miniport
 * is built without optimisation, and there these loops were almost all of the
 * time a stretched copy took (card #161). So they are a file of their own,
 * which the Makefile builds with -O2; the rest of the driver is built as
 * before. They call nothing, use no kernel service and include no header, so
 * the same text also compiles for the host test. Pixels are 32-bit BGRX. */

/* Two pixels, weight 0..256 towards the second. */
static unsigned int mix(unsigned int first, unsigned int second,
                        unsigned int weight)
{
    const unsigned int outer = ((first & 0x00ff00ffu) * (256u - weight) +
                                (second & 0x00ff00ffu) * weight) >> 8;
    const unsigned int green = ((first & 0x0000ff00u) * (256u - weight) +
                                (second & 0x0000ff00u) * weight) >> 8;
    return (outer & 0x00ff00ffu) | (green & 0x0000ff00u);
}

/* The source position, 16.16, of an output pixel's centre. */
unsigned int osvgpu_wddm_stretch_position(unsigned int output,
                                          unsigned int step,
                                          unsigned int source)
{
    long long position = (long long)step * output + step / 2u - 0x8000;
    const long long last = (long long)(source - 1u) << 16;
    if (position < 0)
        position = 0;
    if (position > last)
        position = last;
    return (unsigned int)position;
}

/* One output row of out_width pixels, filtered bilinearly from two source rows
 * of width pixels; weight_y, 0..255, is towards the bottom one. */
void osvgpu_wddm_stretch_row(unsigned int *line, const unsigned int *top,
    const unsigned int *bottom, unsigned int out_width, unsigned int width,
    unsigned int step_x, unsigned int weight_y)
{
    unsigned int column;
    for (column = 0; column < out_width; ++column) {
        const unsigned int x =
            osvgpu_wddm_stretch_position(column, step_x, width);
        const unsigned int left = x >> 16;
        const unsigned int right = left + 1u < width ? left + 1u : left;
        const unsigned int weight_x = (x >> 8) & 0xffu;
        line[column] = mix(mix(top[left], top[right], weight_x),
                           mix(bottom[left], bottom[right], weight_x),
                           weight_y);
    }
}

/* Whether two rows differ; the unused top byte does not count. */
int osvgpu_wddm_rows_differ(const unsigned int *first,
    const unsigned int *second, unsigned int count)
{
    unsigned int column, differs = 0;
    for (column = 0; column < count; ++column)
        differs |= (first[column] ^ second[column]) & 0x00ffffffu;
    return differs != 0;
}

/* How many pixels of two rows differ, the unused top byte aside. Where any do,
 * *left and *right are the first and the last such column. */
unsigned int osvgpu_wddm_row_difference(const unsigned int *first,
    const unsigned int *second, unsigned int count, unsigned int *left,
    unsigned int *right)
{
    unsigned int column, pixels = 0;
    for (column = 0; column < count; ++column) {
        if (!((first[column] ^ second[column]) & 0x00ffffffu))
            continue;
        if (!pixels++)
            *left = column;
        *right = column;
    }
    return pixels;
}
