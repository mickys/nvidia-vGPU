# D3D9: the alpha test (card #102, first piece, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`. With the switch off (the
default) the driver behaves as before.

## What works now

`D3DRS_ALPHATESTENABLE` with all eight `D3DRS_ALPHAFUNC` values, against the low
eight bits of `D3DRS_ALPHAREF`, on the covered pre-transformed draws, textured
and untextured. The caps report all eight in `AlphaCmpCaps`. Draws with the test
enabled were refused before.

The alpha that is tested is the stage's result, after the texture and diffuse
colour are combined, rounded to the 8-bit value it would be stored as. A
discarded pixel writes no colour and no depth.

## How

The packet has no fixed-function alpha test, so the pixel shader discards. The
driver adds one attribute to each vertex, the same on all three corners and read
without interpolation: the reference, and whether a smaller, an equal and a
greater alpha pass. `D3DCMPFUNC` minus one is that three-bit mask. Two more
Shader Model 4 pixel shaders, with and without a texture, and one more vertex
shader hold the test. `D3DCMP_ALWAYS` uses the shaders without it. The extra
attribute is 16 bytes, so one draw takes fewer vertices: 1024 textured ones.

## Check

`tests/test_d3d9_alpha_test.cpp` (`make d3d9-alpha-test-test`) reads the whole
64x64 target back after each of 23 cases and compares every pixel: each compare
function against a texture whose alpha rises by 4 per column, references at the
ends, one no texel has and one with higher bits set, the alpha after a modulate
with the diffuse alpha, five untextured cases, a depth buffer behind discarded
pixels, and the test switched off. The modulate case only checks which pixels
were drawn. `--warp-reference` runs the same cases on adapter 0.

## Not covered

Points and lines with the test on, formats other than A8R8G8B8 under the test,
interpolated alpha across a triangle in an untextured draw, speed, and what the
discard costs early depth testing.
