# PLAN5 — Qualify the existing Windows graphics paths

Historical record. For current work, follow [the rounds process](../AGENTS.md).

Start from OSVGPU 9189143278ede912360e8509a4cd2397a22196c7 on the RTX 6000 Ada-6Q. Ship small, independently replayable changes that establish application-visible behavior. Report three totals separately: newly implemented operations, existing operations newly verified on hardware, and existing native receipts newly indexed. Count each API, feature level, operation and configuration once. Mock callbacks, compiler output and WARP pixels have their own evidence classes.

## Four simultaneous lanes

Use four GPT-6-Luna implementers at low reasoning effort concurrently, one on each assigned Windows guest G01–G04. In addition, assign one GPT-6-Sol independent reviewer at low reasoning effort and one GPT-6-Luna serial merger at low reasoning effort. The parent coordinates and assists; the dedicated merger is the sole serial writer to shared src and publishes each accepted checklist update after independent review. Keep one writer per checkout and one owner per guest; retain the shared resource limits and matched-media requirements for native checks.

| Lane | First deliverable | Acceptance and follow-on |
|---|---|---|
| G01 | D3D10/10.1 and D3D11 FL10_1 native receipt ledger | Map exact API calls, state values, format, adapter, build, expected pixels and observed results from raster, clear/readback and constant-buffer receipts. Record unknown fields. Distinguish setup calls from verified behavior. Give the matrix maintainer stable row identifiers and evidence. |
| G02 | Focused graphics qualification cases | Inventory existing probes first. Select the smallest uncovered case among scissor/viewport, cull/winding, blend/write masks, indexed draws, region copies and texture sampling. Run device and 64×64 staging controls as fresh processes before interpreting hardware results. Each case changes one state and verifies distinguishable pixels with row pitch respected. |
| G03 | NV12 verifier alignment correction | Start from sealed video revision 03. Accept SDK-supported 1,024, 2,048, 4,096 and 8,192 byte alignments, check the exact allocator mask and retain negative controls. Replay provider-owned and caller-owned samples, pitch and truncated UV cases, and the cross-build. Native decoder qualification is separate. |
| G04 | WoW64 qualification and ANGLE follow-on | Reconcile installed-media requirements, pinned UMD/compiler identity and current probe modes. Prepare a repeatable x86 D3D9 HAL and D3D10 draw/readback run. Check x64 control and fallback rejection. Then qualify EGL context, GLES draw, swap and desktop pixels separately using the existing ANGLE probe. Record browser WebGL separately. |

For a blocked hardware run, publish its exact missing input and advance the next independent offline case. Prioritize a verified stock-driver capability capture when available so the matrix can distinguish vendor-advertised optional features from SDK declarations. Keep the main PLAN4 hardware and conformance gates open.

## Patch, review and integration

1. Identify the lane, current src base, disposable run and queue path before starting. Inspect tracked, untracked and ignored state and preserve earlier work. All four lanes share the existing 50% CPU and memory slice, the 100 GiB filesystem free-space floor and 10 GiB per-run cap. Check aggregate headroom before concurrent builds. Put all generated files, caches, temporary directories and private Wine state in the exact run directory.
2. Each coding agent stages only its logical change. Present the binary full-index patch, full base, staged tree ID, SHA-256, replay commands, outcomes, limitations and compact evidence in tmp/qualification-queue. Apply the exported patch to its recorded base in an independent index and verify the tree ID before announcing it.
3. After handoff verification, stop lane-owned processes, record status and cleanup preview, remove the agent’s disposable run directory and return its reusable lane checkout clean. Preserve unrelated or previously staged work and archived evidence. Routine handoff, cleanup and local integration proceed under the user’s standing authorization.
4. The sole reviewer reconstructs the exact submitted tree and exercises the changed behavior plus relevant regressions. Record a verdict against the digest. A changed patch gets a fresh review. The sole merger applies each approved digest individually, verifies current-base compatibility, replays from src, and records the commit and checksums. Preserve concurrent source edits, including the matrix application.
5. Update the matrix only from attributable evidence. Verify feature links and status counts on the built site. A native-pass row includes the chosen adapter, entry point, tested input and observable output. Offline preparation and inaccessible guests remain explicit in the sprint report.

## Exit criteria

Publish the reviewed receipt ledger, independently replayed graphics case, corrected NV12 verifier and WoW64 qualification result or precise deployment blocker. Record ANGLE milestones individually. For every lane, report patch identity, review verdict, integration revision or open blocker, and cleanup outcome. Report outstanding native tests alongside the delivered work.
