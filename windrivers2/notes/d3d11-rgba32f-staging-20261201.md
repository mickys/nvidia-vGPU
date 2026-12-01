# 2D R32G32B32A32_FLOAT staging textures (card #257), 2026-12-01

Card #218 let the user-mode driver create a **1D** staging texture in this
format. A 2D one was still refused, so a sampled 2D texture in the format could
not be read back. **Active in default builds, no switch.**

## Change

Two places in the user-mode driver; the miniport already accepted this linear
allocation in two dimensions.

- Admission: the staging shape (no bind flags, CPU read or write access, no misc
  flags, one level, one slice, one sample, with or without creation data) is now
  admitted for 2D as well as 1D. A 2D one with no creation data reaches the
  check of the data's pitch, which a one-row 1D texture never needed; that check
  has to skip when there is no data. The offline case found the null
  dereference on this card's first base (`bcef1fc1`); card #249, merged while
  this one was in work, rewrote the check with that guard, and its form is kept.
- The linear copy view, which had a 16-byte case only for 1D textures, now has
  one for 2D linear textures too. Copies and `Map` of a staging texture use it.
  **So does `UpdateSubresource`:** by the code it refused a 2D
  `R32G32B32A32_FLOAT` texture before (no view); it now writes a `DEFAULT` one.

## Checks

`test_staging_rgba32f_2d` (in `test_umd_draw`, UMD sweep): 17 by 9 texels,
creation with and without data, a whole and a boxed copy from a sampled texture,
`Map`, a copy back into a sampled texture, `UpdateSubresource` (a box, a short
pitch, the whole texture, a staging target refused), every other staging shape it
lists refused.

`tests/test_d3d11_rgba32f_staging.cpp` (`make d3d11-rgba32f-staging-test`) does
the same steps through the D3D11 runtime at feature level 10_0, on the vGPU and
on WARP in one process, at 17 by 9 and 256 by 64, and compares every read byte
for byte with the expected texels and between the two devices.

Slot c03, round r0009, base b0004, signed trial 2026.11.30.6320 (default
switches; source recorded by the trial script: `main` at `bcef1fc1` plus this
change's driver and test files, tree `bc2b2066`; that is before #249, whose
change to creation pitches affects pitches shorter than a row, and the test uses
a row plus 20 bytes; the final tree was not run on a guest), installed once, then one cold
boot and one run of the test: **`PASS: checks=49 failures=0`, exit 0. All 12
reads (6 per size) had no byte different from the expected texels on either
device, and the vGPU's 12 were the same bytes as WARP's.** No device was
removed. After the run: device problem none, no minidump, bugcheck event or
application error, no display event. The host's `journalctl -k` for the session
(14:49:57 to 14:53:00, 28 kernel lines) had no `NVRM: Xid`; the same search
over 16:25 to 16:26 on 2026-11-30 finds that day's Xid 31. No memory pressure.

## Not covered

- Nothing was drawn or sampled: that a shader sees what a copy or
  `UpdateSubresource` wrote into the sampled texture is not checked here.
- Direct3D 10's runtime; mip chains, arrays and block-linear forms of this
  format (still refused or not made); other sizes.
- One trial, one slot, one run.
