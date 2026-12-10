/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include "../src/kmd/osvgpu_wddm_cursor.h"

static struct osvgpu_cursor_image image;
static struct osvgpu_cursor_under under;
static uint32_t full[OSVGPU_CURSOR_LIMIT * OSVGPU_CURSOR_LIMIT];

int main(void)
{
    const uint32_t desktop = 0xff404040u;
    /* A padded AND plane followed by a padded XOR plane. */
    const uint8_t mono[] = {0x30, 0x55, 0x50, 0x55};
    assert(osvgpu_cursor_set_image(&image, OSVGPU_CURSOR_MONO, 4, 1, 2, 0, 0, mono));
    assert(osvgpu_cursor_pixel(&image, 0, 0, desktop) == 0xff000000u);
    assert(osvgpu_cursor_pixel(&image, 1, 0, desktop) == 0xffffffffu);
    assert(osvgpu_cursor_pixel(&image, 2, 0, desktop) == desktop);
    assert(osvgpu_cursor_pixel(&image, 3, 0, desktop) == 0xffbfbfbfu);

    const uint32_t color[] = {0x00000000u, 0x80402010u, 0xff123456u};
    assert(osvgpu_cursor_set_image(&image, OSVGPU_CURSOR_COLOR, 3, 1, 12, 1, 0, color));
    assert(image.hot_x == 1 && image.hot_y == 0);
    assert(osvgpu_cursor_pixel(&image, 0, 0, desktop) == desktop);
    assert(osvgpu_cursor_pixel(&image, 1, 0, desktop) == 0xff403028u);
    assert(osvgpu_cursor_pixel(&image, 2, 0, desktop) == 0xff123456u);

    const uint32_t masked[] = {0x00123456u, 0xff102040u};
    assert(osvgpu_cursor_set_image(&image, OSVGPU_CURSOR_MASKED, 2, 1, 8, 0, 0, masked));
    assert(!osvgpu_cursor_set_image(&image, OSVGPU_CURSOR_MASKED, 3, 1, 12, 0, 0, color));
    assert(osvgpu_cursor_pixel(&image, 0, 0, desktop) == 0xff123456u);
    assert(osvgpu_cursor_pixel(&image, 1, 0, desktop) == 0xff506000u);

    /* A move restores the previous background and applies the new, clipped
     * shape without touching unrelated pixels or row padding. */
    uint32_t scanout[] = {desktop, desktop, desktop, 0xdeadbeefu,
                          desktop, desktop, desktop, 0xdeadbeefu};
    uint32_t original[8];
    memcpy(original, scanout, sizeof(scanout));
    osvgpu_cursor_draw(&image, &under, scanout, 16, 3, 2, -1, 0);
    assert(scanout[0] == 0xff506000u && scanout[1] == desktop);
    osvgpu_cursor_restore(&under, scanout, 16);
    osvgpu_cursor_draw(&image, &under, scanout, 16, 3, 2, 2, 1);
    assert(scanout[0] == desktop && scanout[6] == 0xff123456u && scanout[7] == 0xdeadbeefu);
    osvgpu_cursor_restore(&under, scanout, 16);
    assert(!memcmp(scanout, original, sizeof(scanout)));

    full[OSVGPU_CURSOR_LIMIT * OSVGPU_CURSOR_LIMIT - 1] = 0xff123456u;
    assert(osvgpu_cursor_set_image(&image, OSVGPU_CURSOR_COLOR,
        OSVGPU_CURSOR_LIMIT, OSVGPU_CURSOR_LIMIT, OSVGPU_CURSOR_LIMIT * 4u, 0, 0, full));
    assert(osvgpu_cursor_pixel(&image, 255, 255, desktop) == 0xff123456u);
    assert(!osvgpu_cursor_set_image(&image, OSVGPU_CURSOR_COLOR, 257, 256, 1028, 0, 0, full));
    assert(!osvgpu_cursor_set_image(&image, OSVGPU_CURSOR_COLOR, 256, 256, 1023, 0, 0, full));
    puts("Cursor overlay: monochrome, alpha, masked XOR, clipped move, restore and 256x256 passed");
    return 0;
}
