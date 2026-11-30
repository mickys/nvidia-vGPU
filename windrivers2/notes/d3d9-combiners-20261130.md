# D3D9: the stage 0 operations (card #117, first piece, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`. With the switch off (the
default) the driver behaves as before. The offline checks came first; the native
run is at the end (card #178).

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
adapter 0. Their first run on a guest is below.

## Native run (card #178, 2026-11-30)

Signed trial 2026.11.30.6207 (`main` at `1bb1a496`, `OSVGPU_INTERNAL_D3D9_HAL=1`),
slot c02, base b0004. `d3d9.dll` still gave a HAL device
(`TextureOpCaps=0x039effff`).

The first run failed 23 checks: 22 of the 24 A8R8G8B8 combiner cases and the
passing half of the alpha test (the two A8R8G8B8 cases that passed sample no
texture). All 24 X8R8G8B8 cases passed. **The test was wrong, not
the driver:** an earlier case writes new contents (`salt` 97) into the texture
those cases then sampled, while their expected values were for the first
contents. The combiner cases now create their own textures. With that, on the
same boot, every check of `test_d3d9_textured_draw` passed (91 of 91, the 51
combiner ones among them, largest difference 1 level). Those 51 draws need more
programs than the 32 kept slots; by the reviewer's replay of the lookup (not by a
counter on the guest) they build 48, hit the cache 3 times and evict 16. No
evicted program is asked for again, so building one a second time did not run. `test_d3d9_alpha_test` and
`test_d3d9_surface_ops` passed too. The guest had no bugcheck or minidump, kept
Code 0, and the host logged no Xid.

**No comparison with WARP was made.** The vGPU is these guests' only display, so
adapter 0, which `--warp-reference` takes, is ours (the test now prints its
name). `Direct3DCreate9On12` with a WARP Direct3D 12 device was tried as a
reference and ignored: `d3d9.dll` loaded our driver and not `d3d9on12.dll`. The
expected values are the operations' formulas as the test computes them. They
were written apart from the shader generator, by the same author. This is a first
piece of the native pass; the comparison with an independent implementation is
card #185.

## Not done

See the follow-up card: shader model 2/3 shaders and the shader DDIs, more
texture stages (with `TEMP`, `SPECULAR`, `CONSTANT` and `RESULTARG`), fog,
specular, sRGB, flat, wireframe and point fill, mip filtering, anisotropy,
border addressing, texture transforms and more coordinate sets.
