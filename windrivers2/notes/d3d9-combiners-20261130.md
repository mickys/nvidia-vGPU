# D3D9: the stage 0 operations (card #117, first piece, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`. With the switch off (the
default) the driver behaves as before. **Not run on a guest**: the checks below
are offline.

## What is new

One fixed-function texture stage now takes every `D3DTOP_*` operation except
`PREMODULATE`, `BUMPENVMAP` and `BUMPENVMAPLUMINANCE`, for colour and, where
Direct3D 9 allows it, for alpha; the three-argument `MULTIPLYADD` and `LERP`
with `D3DTSS_COLORARG0`/`ALPHAARG0`; `D3DTA_TFACTOR` with
`D3DRS_TEXTUREFACTOR`; and `D3DTA_COMPLEMENT` and `D3DTA_ALPHAREPLICATE`.
`TextureOpCaps` reports the operations.

Still refused (`D3DERR_NOTAVAILABLE`): `D3DTA_SPECULAR`, `D3DTA_TEMP` and
`D3DTA_CONSTANT`, an enabled stage 1, and the three operations above.
`D3DTSS_RESULTARG` is not read, as before.

## How

A draw whose stage is a plain product of the texel and the diffuse colour (what
was covered before) takes the same two hand-written shaders as before. Every
other covered stage gets a pixel shader built from Shader Model 4 tokens by
`src/um/osvgpu_d3d9_combiner.h`. Its vertex carries the diffuse colour as it
is, the coordinate and the texture factor (flat), 64 bytes, and 80 with the
alpha test, so one such draw takes at most 1024 vertices (819 with the test).
Up to 32 built shaders are kept per device; after that the oldest slot is
reused. A change of `TFACTOR` builds nothing.

A stage that reads no texture samples none: it needs no coordinate, and the
sampler states do not matter. A draw without a diffuse colour reads white.

One behaviour changed where nothing was refused before: with **no texture
bound**, a covered stage that does not name the texture now runs (for example
`ADD` of diffuse and `TFACTOR`, or `MODULATE` of diffuse with itself). Before,
every draw without a texture drew the diffuse colour. A stage that names the
texture with none bound still does.

## Check

`tests/test_d3d9_combiner.c` (in `make test`) runs each generated shader in a
small interpreter and compares it with the operations' formulas written out a
second time: every covered operation, every covered argument with and without
each modifier in each place, as a colour and as an alpha operation, with
random colours, for textures with and without alpha (2527 shaders). A changed
`LERP` operand gave 88 failures. Under Wine the same program compiles every one
of them, each also with the alpha test, and the two pass-through vertex shaders, with the shader compiler DLL
(`test_d3d9_combiner.exe <osvgpu-shader-compiler.dll>`). In some of them the
result does not depend on the texel that is named (only the alpha of an
X8R8G8B8 one is read, for example), and the compiler drops the sample. The
driver's check of a compiled program now allows fewer samplers than expected,
never more; the first run of this compile check failed on 307 shaders without
that.

`tests/test_d3d9_textured_draw.cpp` gained the cases for a guest: 24 stage
settings on A8R8G8B8 and X8R8G8B8, one without a texture and two with the alpha
test, compared per pixel with tolerance 2; `--warp-reference` runs them on
adapter 0. **They have not been run anywhere**, so neither the driver's pixels
nor the test's expected values are shown against the hardware or WARP. Whether
`d3d9.dll` still gives a HAL device with the added `TextureOpCaps` is not shown
either.

## Not done

See the follow-up card: shader model 2/3 shaders and the shader DDIs, more
texture stages (with `TEMP`, `SPECULAR`, `CONSTANT` and `RESULTARG`), fog,
specular, sRGB, flat, wireframe and point fill, mip filtering, anisotropy,
border addressing, texture transforms and more coordinate sets.
