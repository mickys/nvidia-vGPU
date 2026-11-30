# `GenerateMips` against WARP (card #193, 2026-11-30)

Card #187 found that our `GenerateMips` on a 1280x800 `R8G8B8A8_UNORM` or `B8G8R8A8_UNORM` chain differs from WARP
by more than 1 from level 4 down, by up to 48 at 2x1. **The two filters are different. Direct3D does not define the
filter, so the driver keeps its own.** The driver is unchanged.

## The two rules

Both make each level from the previous level's 8-bit values. The test has them as `reduce_linear` and `reduce_box`.

- **Ours** (`osvgpu_mip_axis` and `osvgpu_generate_mips_untimed`, `src/um/osvgpu_umd_mip.inc`): on each axis, two
  taps weighted linearly around the destination texel's centre. The weighted sum of the four texels is rounded once,
  ties up.
- **WARP's, as observed:** the mean of source texels `2d` and `2d+1` on each axis longer than one, ties to even.
  On an axis of odd length the last texel is not read.

A source axis of even length (or of one texel) makes both rules read the same texels with equal weights, so there
only the treatment of ties differs. On an odd axis they read and weigh different texels. The 1280x800 chain has such
source axes twice: the 25 rows of 40x25, which make level 6, and both sides of 5x3, which make level 9.

The review of card #187 proposed both rules from the counts, without WARP's bytes. A native run has now compared
them with each adapter's bytes.

## Native result

Slot c02, round r0009, base b0004, trial 2026.11.30.6227 (`main` at `073f5eb4`, default switches),
`test_d3d11_mip_upload` with the vGPU and WARP in one process. Two chains per format: 1280x800 with level 0 written
by `UpdateSubresource`, and 1024x512 with level 0 given at creation. 11 levels each.

- **The vGPU's levels equal `reduce_linear`:** 0 differing texels on every level of both chains and both formats.
- **WARP's levels equal `reduce_box`:** 0 differing texels, the same set.
- So every number in card #187's table is the difference between these two rules. Compiled on the host, the test's
  two functions give the table's texel counts, largest differences and channels off by more than 1 on all 11 levels.
  All 44 vGPU-against-WARP lines of the run (two formats, two chains) equal the host figures.
- **The power-of-two chain** never differs from WARP by more than 1 in any channel, on any level. Its source axes are
  all even or one texel long, so ties are the only difference there. On the 1280x800 chain the differences of 2 at
  levels 4 and 5 also come from even sources (accumulated ties). The differences of 10 to 48 begin at level 6, the
  first level made from an odd source (40x25).

This was run twice: first with the test before card #192's repeat of short loads, which then reported 12 loads too
short to judge on RGBA8; and again on the same install with that change, where the whole program ended
`PASS mip upload: 0 failure(s)`. The `GenerateMips` figures were the same. In both runs all 22 levels of the
uploaded chains equalled the CPU model and WARP byte for byte, and `GenerateMips` after the upload equalled
`GenerateMips` from creation data. No bugcheck, display event, application error or hang, and no host Xid
(`journalctl -k` over each run's window).

## Why the driver need not match WARP

- Microsoft's [Direct3D 11.3 functional specification](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm)
  gives no filter for `GenerateMips`. Its mentions of it are about other things, and section 5.9.3.3.1 speaks of
  "whatever algorithm the hardware/driver happens to use to GenerateMips()".
- On an exact tie, rounding up is what the same specification's FLOAT to UNORM conversion does (section 3.2.3.6: add
  0.5 and drop the fraction, with a tolerance of 0.6 ULP).
- Matching WARP would mean leaving the last row or column of an odd level out of the next one, as WARP does.

This does not say that our filter is the best one: on an odd axis it is not an exact area average either. What
NVIDIA's own driver does was not looked at.

## What the test judges now

- The vGPU's `GenerateMips` must equal `reduce_linear` exactly, on both chains. That replaces "within 1 of WARP",
  which compared two filters, and allows no difference.
- The differences from WARP are still printed for each level, and whether WARP still follows `reduce_box`. Neither
  is judged.

**Not covered:** the sRGB path (it filters in linear light), other sizes, and sizes with an odd side at level 0.
