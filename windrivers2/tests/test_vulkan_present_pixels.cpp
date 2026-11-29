// SPDX-License-Identifier: MIT
#include "../src/um/vulkan/present_pixels.hpp"

#include <array>
#include <cstdio>

#ifdef _WIN32
#include "vulkan_present_window.hpp"

static bool check_window(const uint8_t *pixels, int width, int height)
{
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC",
        L"F03 GDI pixel fixture", WS_POPUP | WS_VISIBLE,
        32, 32, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window)
        return false;
    UpdateWindow(window);
    HDC dc = GetDC(window);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    bool match = dc && SetDIBitsToDevice(dc, 0, 0, width, height, 0, 0, 0,
        height, pixels, &info, DIB_RGB_COLORS) == height && GdiFlush();
    if (dc) ReleaseDC(window, dc);
    match = match && check_present_client_pixels(window, width, height, [&](int x, int y) {
        const auto *p = pixels + (y * width + x) * 4;
        return RGB(p[2], p[1], p[0]);
    });
    DestroyWindow(window);
    return match;
}
#endif

int main()
{
    constexpr uint32_t width = 3, height = 2;
    constexpr size_t pitch = 16;
    constexpr std::array<uint8_t, 28> rgba{
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 255, 255, 255, 255,
        21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32
    };
    constexpr std::array<uint8_t, 24> expected{
        3, 2, 1, 4, 7, 6, 5, 8, 11, 10, 9, 12,
        23, 22, 21, 24, 27, 26, 25, 28, 31, 30, 29, 32
    };
    std::array<uint8_t, 24> dib{};
    if (!osvgpu_pack_present_pixels(rgba.data(), rgba.size(), pitch,
            dib.data(), dib.size(), width, height, false) || dib != expected)
        return 1;

    dib.fill(0);
    if (!osvgpu_pack_present_pixels(expected.data(), expected.size(), width * 4,
            dib.data(), dib.size(), width, height, true) || dib != expected)
        return 2;

    if (osvgpu_pack_present_pixels(rgba.data(), rgba.size() - 1, pitch,
            dib.data(), dib.size(), width, height, false) ||
        osvgpu_pack_present_pixels(rgba.data(), rgba.size(), pitch,
            dib.data(), dib.size() - 1, width, height, false) ||
        osvgpu_pack_present_pixels(rgba.data(), rgba.size(), width * 4 - 1,
            dib.data(), dib.size(), width, height, false) || dib != expected)
        return 3;

    std::puts("PASS: BGRA and RGBA pixel packing, exact rows and bounds");
#ifdef _WIN32
    if (!check_window(dib.data(), width, height))
        return 4;
    std::puts("PASS: exact GDI client-area RGB pixels");
#endif
    return 0;
}
