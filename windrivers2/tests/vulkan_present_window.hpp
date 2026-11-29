// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>

template <typename ExpectedPixel>
bool check_present_client_pixels(HWND window, int width, int height, ExpectedPixel expected)
{
    HDC dc = GetDC(window);
    if (!dc) return false;
    bool match = true;
    for (int y = 0; match && y < height; ++y)
        for (int x = 0; match && x < width; ++x)
            match = GetPixel(dc, x, y) == expected(x, y);
    ReleaseDC(window, dc);
    return match;
}
