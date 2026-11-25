# PLAN5 first-wave sprint report

Scope: RTX 6000 Ada-6Q Windows guest driver, first-wave sealed handoffs through local source revision `85d36f0a739fc3c0fde30f79d8319428f99edf3e`. This report indexes the handoffs and their limits; it adds no graphics implementation or matrix rows. `PLAN5.md` accompanies it unchanged from the source workspace as the intended plan documentation.

| Lane | Accepted handoff (SHA-256) and verdict | Local integration | Cleanup and native gap |
| --- | --- | --- | --- |
| G01 | `plan5-g01-02`, `3ea2a078e32ea71d5c2df65bbdef4193c95b7e29cbe5cdf5d8555ef3d63d1c92`; approved after revision 01's unsupported raster-case split was corrected | `645cc079ced6ddbba7c55c16adc9553789ec3c02` | Lane released clean per integration receipt. Eleven historical native receipt rows indexed; original G04 logs unavailable to reviewer, no fresh guest run. |
| G02 | `plan5-g02-01`, `fb511bf0cd1cb26c65fd08c8d987cbf057edfb87a4a797b21ec07723164a9cd8`; approved for offline case | `183b5ebc1c7e98a980544b9a9c69edeb6b31dd1f` | Lane released for reuse after sealed handoff; no guest test. Scissor case cross-compiled, but fresh device and 64×64 staging controls and hardware pixels remain pending. |
| G03 | `plan5-g03-01`, `f74460a284092790828776167ebe7cfb2d3b8d14136827ed65e081286f102531`; approved for offline correction | `a27f50f214cfd5dd5ee9501607ae8f4df9f87b99` | Lane released for reuse after sealed handoff; native decoder runtime remains unqualified. Accepted NV12 alignment bounds 1024/2048/4096/8192, exact allocator mask, pitch and truncated-UV checks were offline verified. |
| G04 | `plan5-g04-03`, `b3879ff1096b21546671799c43c31dba4d4ee5702eda3f738cfdf13165abd709`; approved after revision 01 contradictory receipts and revision 02 conflicting HAL caps were fixed | `85d36f0a739fc3c0fde30f79d8319428f99edf3e` | Reviewer released its checkout; integration receipt records private run and preserves unrelated source files. Native WoW64 requires matched signed x86 media. The separate x64 control, ANGLE and browser trials need attributable installed x64 components, adapter identity, console access and display topology. |

These are the accepted digest and commit pairings. Rejected G01 revision 01 and G04 revisions 01/02 are superseded, not additional delivered work. The G02 and G03 review verdicts explicitly cover offline behavior. Archive references: `tmp/qualification-queue/plan5-batch-review-01/`, `plan5-integrate-01/`, `plan5-g04-review-03/`, and `plan5-g04-integrate-03/`.

## Three distinct metrics

1. **Newly implemented graphics operations: 0.** G02 added a diagnostic scissor pixel probe, G03 corrected a verifier's accepted NV12 alignments, and G04 added an offline receipt verifier. None adds a driver rendering operation or a newly qualified graphics feature.
2. **Existing operations newly verified on hardware in this sprint: 0.** Earlier native pixels indexed by G01 predate this sprint. Compiler output, mock/synthetic receipts, and WARP pixels do not raise this total.
3. **Existing native receipts newly indexed: 11 G01 stable rows (`G01-N01`–`G01-N11`).** These count receipt rows, not 11 distinct feature implementations. Repeated clear, raster and constant-buffer operations across builds are not counted again as features; each API, feature level, operation and configuration requires its own attributable evidence key.

## Native qualification still required

G02 needs fresh-process device and 64×64 staging controls before a G02 scissor hardware run. The scissor rectangle `[12,44)×[10,38)` should produce 896 red and 3200 blue pixels with row pitch respected. G03 needs a native decoder run; its verifier and cross-build are preparation, not decoder evidence. G01's ledger needs original artifacts for stronger per-case state attribution, including unknown exact clear inputs, raster enum values and G04 adapter/feature-level fields. The PLAN4 hardware and conformance gates remain open.

G04 is blocked by **matched signed dual-bitness install media**. The archived `plan4-wow64-package-01/media` contains `osvgpu-wddm.cat.unsigned`, not an installable signed `osvgpu-wddm.cat`; there is no receipt proving that the x86 UMD and shader compiler from the pinned build are installed with the x64 package on the assigned guest. Before native attribution, retain the signed catalog and exact installed package/build hashes, pin I386 UMD and compiler SHA-256 and adapter LUID, then run x86 D3D9 HAL creation/caps and x86 D3D10 draw/readback (2048 expected pixels and pitch) as fresh processes. Require an x64 control on the same adapter and explicit rejection of WARP or other fallback modules. Record device, compiler, draw and readback receipts without contradictory success/failure lines. The integrated G04 verifier checks captured-log attribution offline; synthetic fixtures and its eight unit tests do not supply those native receipts.

Independently of WoW64 deployment, report x64 ANGLE EGL context creation, GLES draw/readback, swap and desktop pixels as separate milestones, and browser WebGL with GPU-process adapter attribution separately. No ANGLE or browser pass is claimed here. A verified stock-driver capability capture is also pending for optional-feature comparisons.

- GL signed integer color queries: exact reviewed digest `dca316ab…`, integrated `000d1e7`; current-source offline ICD and four private Wine state/lighting/clip controls passed. Public routing and native pixels remain open.
- SO02 declaration validation: exact reviewed digest `bf6538ee…` integrated `715d9dd` after SO01 `a7c36c5`; current-source Werror build, typed callback and real DXBC geometry fixture passed offline. Capture, public COM and native execution remain open.
- GL 2D texture parameter float query: exact reviewed digest `528d9cf2…` integrated `6520ee9`; current-source Werror build, private Wine direct ICD query and texture-level regression passed. Legal 1D, border color, priority, resident, public WGL and native pixels remain open.
