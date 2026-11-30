# D3D11 in default builds: no feature level 11_0 device and no Shader Model 4 compute or raw buffers, for now (card #189, 2026-11-30)

## Decision

**Default builds do not offer, for now:** a feature level 11_0 device, and Shader Model 4 raw and structured buffers and
compute shaders on feature level 10. This records the present state, **not** a decision never to offer them: Direct3D 11
stays the project's aim, and the work is on cards #253 (compute and raw/structured buffers on feature level 10) and
#254 (feature level 11_0). Taken by the lane holding the card, under the sprint's rule that nothing waits for an
approval; it can be overturned on those cards.

**Why.** Neither is one fix to an empty-slot rule; each is driver work that is not in the tree. Read from the source at
`1d51f0bf`:

- The user-mode driver offers only Direct3D 10 and 10.1 DDI versions (`osvgpu_get_supported_versions`'s list), reports
  the 3D pipeline level as 10_1 at most, and answers `D3D11DDICAPS_SHADER` with no capability.
- The private compute callbacks (`osvgpu_umd_compute.inc`) are installed only when `device->qualify_compute_prepare`
  is set. Nothing in the driver sets it; a test does (`tests/test_umd_draw.c`).

Why the `ps_4_0` raw and structured shaders are refused (compiler or driver) was not traced.

## What a default build does today

Slot `vgpu-round-c02`, round r0009, base b0004, signed trial 2026.11.30.6233 (`1d51f0bf`, default switches; its package
log records the source before `make`), one boot, `test_d3d11_default_sampler --empty-rest` on the vGPU and then with
`--warp`, each once, as the signed-in user. 26 case lines each.

| Cases | vGPU | WARP |
| --- | --- | --- |
| Everything asked of a feature level 11_0 device (raw and structured pixel reads, the `ps_5_0` `Texture2DMS` load and size, compute): 9 lines | no device, `0x887a0004` | runs |
| `ps_4_0` raw and structured pixel shaders and `cs_4_0` shaders on feature level 10_0: 7 lines | refused at creation, `0x80070057`; `ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x` is 0 | runs; the cap is 1 |
| Empty slots that run: `Texture2DMS<4>` `.Load` in `ps_4_0` and `ps_4_1`, custom border (point, linear), vertex-stage texture and buffer: 6 lines | all zero | the same lines |
| Their bound controls: 4 lines | 2 vertex ones as WARP; the 2 custom-border ones read `7f0040ff` where WARP reads `800040ff` | |

The refused shaders fail before any view is made, so their `[bound]` and `[empty]` lines repeat one create call:
**empty-slot behaviour for raw and structured buffers and for compute is still not exercised on the vGPU.** The two
custom-border lines that differ are linear and point reads through a border colour, the subject of card #154's note
`d3d11-srgb-border-filtering-20261130.md`; they were not examined here.

Health: Code 0 before and after, 0 minidumps, no bugcheck event, no application error and no display/TDR event; host
`journalctl -k` from 21:53:08 to 21:54:59: 8 kernel lines, no `NVRM: Xid` (the 16:25 control search finds that day's
Xid 31). The guest was shut down cleanly. No memory pressure.
