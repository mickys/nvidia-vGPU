# Texture2DMS shaders on a device without multisampled SRVs (card #188, 2026-11-30)

Found by #177: a pixel shader that only declares a `Texture2DMS` (`ps_4_0` with
4 samples, `ps_4_1`) was refused at `CreatePixelShader` and the device was
removed, even with nothing bound to the slot. WARP draws it, reading zero.

**Fix.** The compiler gains `OSVGPU_COMPILE_NULL_MULTISAMPLE`
(`include/osvgpu/compiler.h`): `txf_ms`, `txs` and `texture_samples` on an MS
sampler outside the SPIR-V sampled profile are rewritten to zero, the shader
claims no slot in `srv_mask` and no sampler, and the draw reads zero as
Direct3D defines for an empty slot. The UMD sets the flag on **every** device
(`src/um/osvgpu_umd_shader.inc`).

**The condition that makes the flag safe** (coordinator decision on the #188
review): no device can bind a multisampled resource as a shader resource. The
4x colour path admits `BindFlags` of exactly `RENDER_TARGET`, or
`RENDER_TARGET|PRESENT` for the discard primary, and the 4x `D24S8` path takes
`DEPTH_STENCIL` only; every other resource path needs a sample count of 1.
Whoever adds a multisampled shader resource view must revisit the flag.

**FXC detail** (saved disassembly in the hand-in): with a declared count,
`Texture2DMS<float4, 4>.GetDimensions` is baked into the bytecode
(`mov o0.zw, l(0,0,4.000000,0)`), and only the size comes from the slot
(`resinfo_uint`); without one, FXC emits `sampleinfo` for the count. Both slot
reads return zero from an empty slot; the declared count is not a slot read
and still returns the baked-in 4.

**Guest** (c04, trial 2026.11.30.6403, built from the first version of this
change — the guest ran nothing from later versions; #187 also used version
6403 for a different build): `Texture2DMS<4>` `.Load`, `ps_4_0` and
`ps_4_1`, empty slot, draw all zero, identical to WARP, no device removal; the
run reaches `empty rest: done`. The `ps_5_0` rerun waits on #189 (no feature
level 11_0 device in default builds).

**Guest, merged code** (card #235): signed trial 2026.11.30.6124 from `main` at
`06f9d069` (contains the merge `54a3105a`; no source change; default switches),
slot c01, round r0009, one cold boot after the install.
`test_d3d11_default_sampler --empty-rest`, then with `--warp`, in the same
session:

- `Texture2DMS<4>` `.Load`, `ps_4_0` and `ps_4_1`, empty slot: drawn on our
  driver (the UMD loaded from the installed package) with picture hash
  `b43a063055adc383`, no non-zero value, the same line as WARP's. Neither case
  reported a refused shader or a removed device, and the run reached
  `empty rest: done`.
- The other lines, as printed. Drawn on our driver: the custom border and
  vertex-stage cases, whose empty pictures have WARP's hash; the two
  vertex-stage bound pictures also do, and the two bound custom-border pictures
  do not (first pixel `7f0040ff` against WARP's `800040ff`, as card #177's
  table records). Not run on our driver: every `ps_5_0`, compute `cs_5_0` and
  unsuffixed raw and structured case (no device at that feature level,
  `0x887a0004`), and the `ps_4_0` raw and structured and `cs_4_0` cases (shader
  rejected, `0x80070057`). WARP ran all of them.
- Code 0 before and after the test, no minidump, bugcheck 1001, application
  error or display or TDR event. `journalctl -k` on the host (33 kernel lines,
  watched during the run) had no `NVRM: Xid`. No memory pressure.
