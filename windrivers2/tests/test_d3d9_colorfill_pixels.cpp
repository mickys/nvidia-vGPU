#include "../src/um/osvgpu_d3d9_colorfill_pixels.hpp"
#include <vector>
#include <cstdio>
#include <cstring>
int main()
{
    using namespace osvgpu_colorfill;
    const int pitch = width * 4 + 32;
    std::vector<unsigned char> bytes(static_cast<size_t>(pitch) * height, 0xa5);
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            const uint32_t value = x >= left && x < right && y >= top && y < bottom ? foreground : background;
            std::memcpy(bytes.data() + static_cast<size_t>(y) * pitch + x * 4, &value, 4);
        }
    Result r;
    const unsigned expected_inside = (right - left) * (bottom - top);
    auto valid = [&] { return check(bytes.data(), pitch, r) && r.bad == 0 &&
        r.inside == expected_inside && r.outside == width * height - expected_inside; };
    if (!valid()) return 1;
    bytes[static_cast<size_t>(top) * pitch + (left - 1) * 4] ^= 1;
    if (!check(bytes.data(), pitch, r) || r.bad != 1) return 2;
    bytes[static_cast<size_t>(top) * pitch + (left - 1) * 4] ^= 1;
    bytes[static_cast<size_t>(top) * pitch + left * 4] ^= 1;
    if (!check(bytes.data(), pitch, r) || r.bad != 1) return 3;
    bytes[static_cast<size_t>(top) * pitch + left * 4] ^= 1;
    if (!valid() || check(bytes.data(), width * 4 - 4, r) || check(bytes.data(), -pitch, r) ||
        check(bytes.data(), pitch + 1, r) || check(nullptr, pitch, r)) return 4;
    if (!check(bytes.data(), pitch, r, true) || r.bad != 0) return 5;
    bytes[static_cast<size_t>(top) * pitch + left * 4 + 3] ^= 1;
    bytes[static_cast<size_t>(top) * pitch + (left - 1) * 4 + 3] ^= 1;
    if (!check(bytes.data(), pitch, r, true) || r.bad != 2 || !valid()) return 6;
    puts("A8R8G8B8 detects both alpha errors, X8R8G8B8 ignores both: PASS");
    puts("padded pitch, adjacent/interior corruption, and invalid pitches: PASS");
    return 0;
}
