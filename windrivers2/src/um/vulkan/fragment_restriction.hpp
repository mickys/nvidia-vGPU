// SPDX-License-Identifier: MIT
// Per-draw fragment restrictions of VK_EXT_discard_rectangles,
// VK_EXT_color_write_enable and the sample mask. See fragment_restriction.inc.
#ifndef OSVGPU_VULKAN_FRAGMENT_RESTRICTION_HPP
#define OSVGPU_VULKAN_FRAGMENT_RESTRICTION_HPP

#include <cstdint>
#include <cstring>
#include <vulkan/vulkan.h>

// The minimum the extension requires.
constexpr uint32_t osvgpu_max_discard_rectangles = 4;

// What a graphics pipeline fixes, and which values it leaves to commands. A
// static value is meaningful only while the matching "dynamic" flag is false.
struct osvgpu_pipeline_fragment_state {
    bool dynamic_discard_rectangles, dynamic_discard_enable, dynamic_discard_mode;
    bool dynamic_color_write, dynamic_sample_mask;
    bool discard_enable, color_write;
    // The blend attachment's colorWriteMask.
    VkColorComponentFlags color_write_mask;
    VkSampleMask sample_mask;
    // Rectangles that take part in the test, static or dynamic.
    uint32_t discard_count;
    VkDiscardRectangleModeEXT discard_mode;
    VkRect2D discard_rectangles[osvgpu_max_discard_rectangles];
};

// What one recorded draw has to apply. All zero means no restriction, which is
// what every record that is not a draw with a pipeline holds.
struct osvgpu_draw_fragment_state {
    // The sample mask removes the only sample, so no fragment has coverage:
    // nothing at all is written and the draw is not sent.
    bool no_coverage;
    // VkColorComponentFlags bits of the color attachment this draw must leave
    // unchanged: the ones outside colorWriteMask, or all four while color
    // writes are disabled.
    uint32_t preserve_channels;
    bool discard_enabled;
    VkDiscardRectangleModeEXT discard_mode;
    uint32_t discard_count;
    VkRect2D discard_rectangles[osvgpu_max_discard_rectangles];
};

// A box in framebuffer coordinates: x0, y0 inside, x1, y1 outside.
struct osvgpu_fragment_box {
    int32_t x0, y0, x1, y1;
};

// n rectangles cut a box into at most 2n+1 horizontal bands of at most n+1
// pieces each.
constexpr uint32_t osvgpu_max_fragment_boxes =
    (2 * osvgpu_max_discard_rectangles + 1) * (osvgpu_max_discard_rectangles + 1);

// Writes disjoint boxes that cover exactly the part of "scissor" that passes
// the discard rectangle test: inside any rectangle in inclusive mode, outside
// every rectangle in exclusive mode. With "count" zero no rectangle is
// specified and the test leaves coverage unaffected in both modes. That differs
// from rectangles that are specified but empty or outside: none of them
// includes a pixel. Returns the number of boxes, which may be zero.
// Rectangles may lie partly or wholly outside the scissor, start at negative
// coordinates, be empty or overlap each other.
static inline uint32_t osvgpu_discard_boxes(const osvgpu_fragment_box &scissor,
    const VkRect2D *rectangles, uint32_t count, VkDiscardRectangleModeEXT mode,
    osvgpu_fragment_box (&out)[osvgpu_max_fragment_boxes])
{
    if (scissor.x1 <= scissor.x0 || scissor.y1 <= scissor.y0) return 0;
    if (!count) {
        out[0] = scissor;
        return 1;
    }
    if (count > osvgpu_max_discard_rectangles) count = osvgpu_max_discard_rectangles;
    // The rectangles clipped to the scissor; empty results are dropped. The
    // sums are wide: a static rectangle may end beyond the int32 range.
    osvgpu_fragment_box clipped[osvgpu_max_discard_rectangles];
    uint32_t boxes = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const VkRect2D &r = rectangles[i];
        const int64_t x0 = r.offset.x > scissor.x0 ? r.offset.x : scissor.x0;
        const int64_t y0 = r.offset.y > scissor.y0 ? r.offset.y : scissor.y0;
        int64_t x1 = int64_t{r.offset.x} + r.extent.width;
        int64_t y1 = int64_t{r.offset.y} + r.extent.height;
        if (x1 > scissor.x1) x1 = scissor.x1;
        if (y1 > scissor.y1) y1 = scissor.y1;
        if (x1 <= x0 || y1 <= y0) continue;
        clipped[boxes++] = {static_cast<int32_t>(x0), static_cast<int32_t>(y0),
            static_cast<int32_t>(x1), static_cast<int32_t>(y1)};
    }
    // Band edges, sorted and unique.
    int32_t edges[2 * osvgpu_max_discard_rectangles + 2];
    uint32_t edge_count = 0;
    const auto add_edge = [&](int32_t y) {
        uint32_t at = 0;
        while (at < edge_count && edges[at] < y) ++at;
        if (at < edge_count && edges[at] == y) return;
        for (uint32_t i = edge_count; i > at; --i) edges[i] = edges[i - 1];
        edges[at] = y;
        ++edge_count;
    };
    add_edge(scissor.y0);
    add_edge(scissor.y1);
    for (uint32_t i = 0; i < boxes; ++i) {
        add_edge(clipped[i].y0);
        add_edge(clipped[i].y1);
    }
    struct span { int32_t x0, x1; };
    uint32_t written = 0;
    // The pieces of the previous band, so equal neighbours become one box.
    uint32_t previous_first = 0, previous_count = 0;
    for (uint32_t band = 0; band + 1 < edge_count; ++band) {
        const int32_t top = edges[band], bottom = edges[band + 1];
        // The union of the rectangles that cross this band, sorted and merged.
        span covered[osvgpu_max_discard_rectangles];
        uint32_t covered_count = 0;
        for (uint32_t i = 0; i < boxes; ++i) {
            if (clipped[i].y0 > top || clipped[i].y1 < bottom) continue;
            uint32_t at = covered_count;
            while (at && covered[at - 1].x0 > clipped[i].x0) {
                covered[at] = covered[at - 1];
                --at;
            }
            covered[at] = {clipped[i].x0, clipped[i].x1};
            ++covered_count;
        }
        uint32_t merged = 0;
        for (uint32_t i = 0; i < covered_count; ++i) {
            if (merged && covered[i].x0 <= covered[merged - 1].x1) {
                if (covered[i].x1 > covered[merged - 1].x1) covered[merged - 1].x1 = covered[i].x1;
            } else {
                covered[merged++] = covered[i];
            }
        }
        span pass[osvgpu_max_discard_rectangles + 1];
        uint32_t pass_count = 0;
        if (mode == VK_DISCARD_RECTANGLE_MODE_INCLUSIVE_EXT) {
            for (uint32_t i = 0; i < merged; ++i) pass[pass_count++] = covered[i];
        } else {
            int32_t x = scissor.x0;
            for (uint32_t i = 0; i < merged; ++i) {
                if (covered[i].x0 > x) pass[pass_count++] = {x, covered[i].x0};
                x = covered[i].x1;
            }
            if (scissor.x1 > x) pass[pass_count++] = {x, scissor.x1};
        }
        bool same = pass_count == previous_count && pass_count != 0;
        for (uint32_t i = 0; same && i < pass_count; ++i)
            same = out[previous_first + i].x0 == pass[i].x0 &&
                out[previous_first + i].x1 == pass[i].x1 &&
                out[previous_first + i].y1 == top;
        if (same) {
            for (uint32_t i = 0; i < pass_count; ++i) out[previous_first + i].y1 = bottom;
            continue;
        }
        previous_first = written;
        previous_count = pass_count;
        for (uint32_t i = 0; i < pass_count; ++i)
            out[written++] = {pass[i].x0, top, pass[i].x1, bottom};
    }
    return written;
}

#endif
