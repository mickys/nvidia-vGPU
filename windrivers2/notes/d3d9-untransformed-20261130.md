# D3D9: untransformed draws without a texture (card #107, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`.

The driver's caps claim no hardware vertex processing, so `d3d9.dll` transforms
and lights `D3DFVF_XYZ` vertices itself and hands the driver `XYZRHW` ones.
Textured draws of this kind already worked. Untextured ones failed: the
application got `E_FAIL`.

## Cause

Read from a trace build of the driver. For its own transformed vertices without a
texture, the runtime declares a position, a diffuse colour and a **one-float**
`TEXCOORD0`. The driver took a texture coordinate only as two floats and refused
the whole declaration.

## Change

The declaration check skips what a draw does not read: coordinate sets other than
a two-float `TEXCOORD0`, and a second colour (specular) while
`D3DRS_SPECULARENABLE` is off. A draw that samples still needs the two-float
`TEXCOORD0`. A second colour with specular on is still refused, since the driver
does not add it.

## Check

`tests/test_d3d9_untransformed.cpp` (`make d3d9-untransformed-test`) reads the
whole 64x64 target back after each of 11 cases: unlit colour, a world
translation, a rectangle the runtime has to clip, a directional light at full and
half intensity, a draw from a vertex buffer and an indexed one from buffers, and
textured draws without and with a diffuse colour, with a perspective divide and
with lighting. `--warp-reference` runs it on adapter 0.

Run once natively on slot c04, on the kernel of signed trial 2026.11.29.5512
(main `e576ba92`, switch on):

- with that trial's own driver, the seven untextured draw calls returned
  `E_FAIL` and the four textured cases passed;
- with the fixed user-mode driver swapped into its driver store, 11/11;
- adapter 0, 11/11.

In the same session `test_d3d9_textured_draw`, `test_d3d9_surface_ops` and
`osvgpu-api-probe` `d3d9-draw`, `-indexed`, `-blend`, `-depth` and `-stencil`
passed with the fixed driver.

## Not covered

Specular lighting, fog, point and spot lights, vertex blending, texture-coordinate
generation and transforms, perspective with geometry that is not parallel to the
screen, `ProcessVertices`, and speed. The transform and lighting arithmetic is the
runtime's, not the driver's.
