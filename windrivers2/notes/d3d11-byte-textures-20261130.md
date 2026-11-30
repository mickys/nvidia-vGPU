# A8_UNORM and R8_UNORM default-usage textures on a guest (card #163, 2026-11-30)

Native pass for #141. Signed trial 2026.11.30.6305 (`main` at `e87c6fed`,
default switches), slot c03, `tests/test_d3d11_byte_textures.cpp`
(`make d3d11-byte-textures-test`), as the signed-in user on our adapter
(feature level 10_1) and, with `--warp`, on WARP (11_0). One run each.

## Texels: correct

A8 and R8, at 64x16 and 2048x2048: creation with initial data (rows 40 bytes
longer than the width), `UpdateSubresource` of the whole texture (source pitch
width+20) and of a rectangle from a wider source, `CopyResource` from staging
and a rectangle `CopySubresourceRegion` from staging. After each step every
texel was compared twice, through a staging readback and sampled with a point
sampler in a draw into an RGBA8 target. On both adapters: 40 checks, no wrong
texel. Each adapter was compared with the same expected texels.

## A one-row update with source pitch 0 removes the device

64x16, one row, `SrcRowPitch` 0:

| Format | Our adapter | WARP |
| --- | --- | --- |
| A8, R8 | removed, `0x887a0020` | row updated |
| R8G8B8A8 (control) | removed, `0x887a0020` | row updated |

`osvgpu_update_untimed` refused `source_pitch < copy_bytes` even when only one
row is read, and the runtime removes the device on such an error. For A8 this
was new with #141, which made one-byte textures use the caller's pitch (by code;
the older build was not run on a guest). For four-byte textures the check was
older. Card #165.

Card #165 makes a one-row update ignore the pitch. The test run above only
recorded these three cases and ended `PASS checks=40 failures=0`. Since #165 it
judges them, one check per format (device still there, every byte of the row
written, no other byte changed), so a full run has 43 checks.

## With #165 the one-row update works (card #183, 2026-11-30)

Signed trial 2026.11.30.6307 (`main` at `55fb8b99`, default switches), slot c03,
one run on each adapter: `PASS checks=43 failures=0`, exit 0, on ours and on
WARP. For A8, R8 and the RGBA8 control the whole row was written (64, 64 and 256
bytes), no other byte changed, and the removed reason was 0 before the update,
before Flush, after it and at the end. After the runs: Code 0, no minidump, no
`MEMORY.DMP`, no bugcheck 1001, no display 4101, no application fault. The
host's kernel journal for the run (17:29:15 to 17:33:20, 59 kernel lines) had no
`NVRM: Xid` line; the same search over 16:25 to 16:26 finds that day's Xid 31.

This confirms the cause given above: #165's driver change only stops a one-row
update from looking at the pitch, and the same calls now succeed. The pitch the
runtime hands the driver was not traced, so its value is not on record.

## R8 and A8 as render targets

On our adapter `CheckFormatSupport` tells the application that A8 and R8
support render targets, although the driver answers sample-only for them (the
driver's answer to the runtime was not traced; the runtime may add what the
feature level requires). Creating a 64x64 texture of either with shader-resource
and render-target binds fails with `0x8007000e`; the device stays. WARP creates
both.

**Card #170, offline:** the cause of `0x8007000e` is in the code: the driver
refused the render-target bind when the resource was sized, and a refused size
reaches the application as `E_OUTOFMEMORY`. Since #170 a one-level 2D A8 or R8
texture in default usage can be a render target (with or without sampling, not
shared and not presented), and the driver reports sample, render-target and
blend support for both. Such a target has the block-linear backing other
offscreen targets have, at one byte a texel, with C997 colour target codes
`0xf3` (R8) and `0xf7` (A8); the miniport's clear no longer refuses the two
formats (its linear path still takes only four-byte texels). Offline: the clear
and draw encoding, and exact texels through the creation upload, a copy to and
from linear staging rows and `UpdateSubresource`. **No GPU has rendered into
one yet**: what a clear, a draw or a blend writes needs a guest, and so does
Direct2D, which may now take A8 targets. `_TYPELESS` parents, mip chains and
arrays of these formats are still refused.

## Not covered

Edge was not run: its GPU path needs the 4x sample counts that this build does
not report (`edge-skia-msaa-20261130.md`, cards #75 and #140), and no
diagnostic build with them was made. Mip chains, arrays, `Map` of dynamic
textures and other one-byte uses were not run.
