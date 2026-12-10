// SPDX-License-Identifier: MIT
// Use Microsoft's D3D11 reference tessellator for fixed-function execution.
#include "tessellator.hpp"
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static std::vector<uint32_t> read_words(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    assert(file);
    std::vector<uint32_t> words;
    uint32_t word;
    while (file.read(reinterpret_cast<char *>(&word), sizeof(word)))
        words.push_back(word);
    assert(file.eof() && file.gcount() == 0 && !words.empty());
    return words;
}

static unsigned tessellation_state(const std::string &dir)
{
    const auto push = read_words(dir + "/tessellation.push");
    for (size_t i = 0; i < push.size();) {
        const uint32_t header = push[i++];
        if ((header >> 29) == 4) continue;
        const unsigned count = (header >> 16) & 0x1fff;
        assert((header >> 29) == 1 && count && count <= push.size() - i);
        if ((header & 0xfff) * 4 == 0x0320) {
            assert(count == 1);
            return push[i];
        }
        i += count;
    }
    assert(false && "missing tessellation state");
    return 0;
}

// The compiler profile admits constants only at these fixture-specific
// SHEX positions. Use the same input actually replayed through the UMD.
static std::array<float, 2> hull_factors(const std::string &dir, unsigned a, unsigned b)
{
    const auto words = read_words(dir + "/hull.dxbc");
    assert(words.size() >= 8 && words[0] == 0x43425844 &&
        words[6] == words.size() * sizeof(uint32_t) && words[7] <= words.size() - 8);
    for (unsigned i = 0; i < words[7]; ++i) {
        const unsigned offset = words[8 + i] / 4;
        assert(!(words[8 + i] % 4) && offset <= words.size() - 2);
        if (words[offset] != 0x58454853) continue;
        const unsigned count = words[offset + 1] / 4;
        assert(!(words[offset + 1] % 4) && count <= words.size() - offset - 2);
        assert(a < count && b < count);
        std::array<float, 2> factors;
        std::memcpy(&factors[0], &words[offset + 2 + a], sizeof(float));
        std::memcpy(&factors[1], &words[offset + 2 + b], sizeof(float));
        return factors;
    }
    assert(false && "missing hull instruction stream");
    return {};
}

static void match(CHWTessellator &tess, const std::vector<DOMAIN_POINT> &expected, int indices)
{
    assert(tess.GetPointCount() == static_cast<int>(expected.size()));
    assert(tess.GetIndexCount() == indices);
    const DOMAIN_POINT *points = tess.GetPoints();
    std::vector<bool> matched(expected.size());
    for (int i = 0; i < tess.GetPointCount(); ++i) {
        size_t found = 0;
        for (; found < expected.size(); ++found) {
            if (!matched[found] && std::abs(points[i].u - expected[found].u) <= 1.f / 65536 &&
                std::abs(points[i].v - expected[found].v) <= 1.f / 65536)
                break;
        }
        assert(found < expected.size());
        matched[found] = true;
    }
    for (int i = 0; i < indices; ++i)
        assert(tess.GetIndices()[i] >= 0 && tess.GetIndices()[i] < tess.GetPointCount());
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    CHWTessellator tess;
    assert(tessellation_state(argv[1]) == 0x201);
    tess.Init(PIPE_TESSELLATOR_PARTITIONING_INTEGER, PIPE_TESSELLATOR_OUTPUT_TRIANGLE_CW);
    const auto tri = hull_factors(argv[1], 41, 52);
    tess.TessellateTriDomain(tri[0], tri[0], tri[0], tri[1]);
    // Control points at axial unit vertices make barycentric x/y equal u/v.
    match(tess, {{0, 0}, {0, 1}, {1, 0}, {0.5f, 0}, {0, 0.5f}, {0.5f, 0.5f},
        {1.f/3, 1.f/3}}, 18);
    puts("PASS triangle integer: seven points, three edge midpoints and centroid, six triangles");

    assert(tessellation_state(argv[2]) == 0x222);
    tess.Init(PIPE_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN, PIPE_TESSELLATOR_OUTPUT_TRIANGLE_CW);
    const auto quad = hull_factors(argv[2], 45, 76);
    tess.TessellateQuadDomain(quad[0], quad[0], quad[0], quad[0], quad[1], quad[1]);
    // Bilinear interpolation of the unit-square control points returns u/v.
    const std::array<float, 5> axis = {0, 7.f/16, 0.5f, 9.f/16, 1};
    std::vector<DOMAIN_POINT> expected;
    for (float v : axis)
        for (float u : axis)
            expected.push_back({u, v});
    match(tess, expected, 96);
    puts("PASS quad fractional even: 25 points, split axes at 7/16 and 9/16, 32 triangles");

    assert(tessellation_state(argv[3]) == 0x110);
    tess.Init(PIPE_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD, PIPE_TESSELLATOR_OUTPUT_LINE);
    const auto line = hull_factors(argv[3], 11, 15);
    tess.TessellateIsoLineDomain(line[0], line[1]);
    // A unit horizontal control segment plus the fixture's y offset returns u/v.
    match(tess, {{0, 0}, {0.25f, 0}, {0.75f, 0}, {1, 0}, {0, 0.5f},
        {0.25f, 0.5f}, {0.75f, 0.5f}, {1, 0.5f}}, 12);
    puts("PASS isoline fractional odd: eight points, two lines at v=0 and v=1/2, six segments");
}
