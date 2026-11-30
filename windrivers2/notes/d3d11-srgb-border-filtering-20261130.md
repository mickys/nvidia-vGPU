# sRGB views, custom border colour, linear filtering: where the two levels come from (card #154, 2026-11-30)

**The border is not the cause.** The same differences from WARP appear with no
border at all, when ordinary texels hold the border's bytes. They come from how
the GPU filters sRGB texels linearly.

## Run

Slot c03, base b0004, signed trial 2026.11.30.6308 (`main` at `3c67ab2b`, default
switches), as the signed-in user, one run.

- `test_d3d11_default_sampler --border-compare` reproduced card #149's result:
  34 cases match, 2 differ (orange, linear, R8G8B8A8 sRGB 28 pixels and B8G8R8A8
  sRGB 2 pixels, largest difference 2), 8 BC cases not admitted.
- `tests/test_d3d11_srgb_border.cpp` (`make d3d11-srgb-border-test`) draws the
  same 4x4 sRGB pattern over coordinates -0.5..1.5 on the vGPU and on WARP in
  one process, into R16G16B16A16_FLOAT (the vGPU refused an
  R32G32B32A32_FLOAT target, `0x8007000e`). Three ways: the border sampler with
  the orange (1, 0.25, 0, 0.5); the border sampler with a colour 8-bit texels
  hold exactly (linear 1, 0.25015828, 0, 128/255); and no border, the pattern
  inside a 16x16 texture whose other texels hold those bytes, with `CLAMP`. It
  also compares with exact arithmetic (exact sRGB decode, then bilinear weights,
  all whole sixteenths here). "Level" below is linear value times 255.

## Results (linear filtering)

| Comparison | R8G8B8A8 sRGB | B8G8R8A8 sRGB |
| --- | --- | --- |
| vGPU, exact border against texels | equal (0.0000 levels) | equal |
| WARP, exact border against texels | equal | equal |
| vGPU against WARP, **texels, no border** | 28 pixels over 1 level in UNORM8, largest 2 (1.67 levels in float) | 2 pixels, largest 2 (1.25) |
| vGPU against WARP, orange border | the same: 28, 2, 1.67 | the same: 2, 2, 1.25 |
| vGPU against exact math, orange border | 1.67 levels, 3.6 sRGB codes | 1.26 levels, 2.3 sRGB codes |
| WARP against exact math, orange border | 0.12 levels, 0.08 sRGB codes | 0.12 levels, 0.08 sRGB codes |
| vGPU, pixels that read pattern texels only, against exact math | at most 0.46 levels | at most 0.46 levels |

With point filtering both adapters are within 0.57 levels of each other and of
exact math in every picture (vGPU red, green and blue within 0.22 sRGB codes).

**The 8-bit sRGB copy of the colour is not the cause either.** The copy of the
orange's green is 137, whose exact value is 0.25016 against 0.25. On the vGPU
the orange and the exact colour give the same red, green and blue. Only alpha
differs, by about one level: the vGPU returns 0.4978 for the border alpha 0.5
where WARP returns 0.5.

**The card's example pixel, (16, 32), R8G8B8A8.** Its footprint reads red 255
(outside, weight 7/16) and red 20 (inside, 9/16; 0.0070 linear). Exact math and
WARP give 0.4414 (112.57 and 112.56 levels, 113 in UNORM8). The vGPU returns
111.5625 levels, which is exactly 7/16, from the border and from ordinary texels
alike: the dark texels add nothing. Green and blue there are within 0.1 level.
In the largest case, pixel (19, 20), the vGPU returns exactly 1/16 where exact
math gives 0.0691.

So on this GPU, with the headers this driver writes, linear filtering of an sRGB
texture can lose the contribution of a dark texel blended with a bright one.
What precision the GPU filters at, and at which values the loss starts, was not
measured. Whether a texture or sampler header field changes it, and what
NVIDIA's own driver returns, were not examined (card #191).

## Against Direct3D's rules: not shown to be within tolerance

From the Direct3D 11.3 functional specification:

- 3.2.3.7 allows sRGB-to-linear conversion 0.5 ULP on the sRGB side. The vGPU's
  point-sampled values are within that of exact math.
- 7.18.16.2: "Texture filtering operations performed on fixed point formats must
  be done with at least as much precision as the format."
- 7.18.9.1: the border colour is given in linear space and "snapped to the
  precision the hardware performs filtering at for the format" (this covers the
  alpha above).

Section 7.18, which was read in full, states no error bound for a filtered sRGB
result and nothing about converting before filtering. Parts of the
specification were not read. The measured error, up to 3.6 sRGB codes, is more
than one step of the format, so this note does **not** record the difference as
within tolerance. That question is open (card #191).

## Run health

Code 0 before and after, no minidump, no `MEMORY.DMP`, no bugcheck 1001, no
display 4101, no application fault. The host's kernel journal for the run
(17:38:44 to 17:42:24, 64 kernel lines) had no `NVRM: Xid` line; the same search
over 16:25 to 16:26 finds that day's Xid 31.
