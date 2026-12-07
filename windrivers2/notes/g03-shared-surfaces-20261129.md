# Shared surfaces between processes (goal 5, card #5), 2026-11-29

## Cause

A shared texture could not be opened by another process. On main with the device-creation fix, trials 5302 and
5303, `osvgpu-d3d11-shared-test.exe hardware cross-process` failed: the consumer's `OpenSharedResource` returned
`0x8876017c` (out of video memory). Opening inside one process worked.

The UMD allocated every resource over its own client pages (`pSystemMem`), and the miniport reported them as
`ExistingSysMem` and locked the creator's pages. Those pages belong to the creating process. The primary and
standard surfaces, which DWM does open across processes, do not use this path.

## Fix

For a shared 2D texture with the single-level linear RGBA8 or BGRA8 layout:

- The UMD passes no `pSystemMem` and a zero `user_address`, and uploads initial data through `LockCb`.
- The miniport treats that description as *section backed*: it allocates placeholder pages, reports neither
  `ExistingSysMem` nor `Cached`, and binds VidMm's section pages at the aperture map (and releases them at unmap),
  with the code already used for standard surfaces. The private description is unchanged, so an opener still sees
  the shared view format.

The UMD and miniport must be updated together. An older miniport refuses a zero `user_address`.

Not covered: shared textures in any other format or layout keep the client pages and still cannot be opened by
another process.

## Native results

Round r0006, base b0003, slot c03, signed trial 2026.11.29.5304 = main `d1f55d1c` + this change. Code 0. After
all the runs below, the `dwm.exe` started at boot was still running with the OSVGPU UMD, with no `Dwminit` exit.

`osvgpu-d3d11-shared-test.exe`: `hardware`, `hardware event`, `hardware format-share unorm|srgb|typeless`,
`hardware cross-process` (six handoffs, all pixels exact), `hardware producer-exit` and `producer-exit-rundown`
pass, and so does `warp cross-process` as the reference. `producer-exit-sequence` only accepts the `local`
backend and exits 2 on `hardware`; it was not run there.

`tests/test_d3d11_shared_cost.cpp` (`make d3d11-shared-cost-test`): producer and consumer are two processes. The
consumer opens the surface 20 times and each time samples it in a draw into its own target, as a compositor does,
and checks every pixel. It then clears the shared surface, and the producer checks every pixel of its own
resource. All six runs pass: legacy handle, legacy handle with keyed mutex, and NT handle (opened by name) with
keyed mutex, each at 256x256 and 800x600.

Microseconds, one run per row, in run order:

| Kind | Size | Create | Open median | Open max | First use median | First use max |
| --- | --- | --- | --- | --- | --- | --- |
| legacy | 256x256 | 278928 | 1943 | 3959 | 97049 | 283307 |
| legacy | 800x600 | 104366 | 1513 | 2322 | 6506 | 10433 |
| keyed | 256x256 | 105241 | 1266 | 1888 | 4915 | 6206 |
| keyed | 800x600 | 99317 | 1195 | 2363 | 5855 | 7734 |
| NT | 256x256 | 95513 | 1315 | 2153 | 4868 | 7121 |
| NT | 800x600 | 105132 | 1213 | 1764 | 6367 | 8231 |

"First use" is the time from the opened texture to the finished draw: view creation, key acquire, draw and an
event-query wait.

The roughly 100 ms first-use median belongs to run order, not to size or kind. In a second session the first run
after copying the programs to the guest was legacy **800x600**, with a median of 100.7 ms. The three runs after it
(256x256, 800x600, 256x256) had medians of 4.9 to 7.1 ms. All 20 opens of the first run are affected. The cause
was not established.

A later session (trial 5306, card #32; 800x600) had it in its first **two** cost runs, legacy (102.9 ms) and keyed
(100.4 ms), while the third, NT, took 7.0 ms. So it occurs early in a session and is not limited to the very first
run. The cause is still unknown.

Creation takes about 100 ms (more in the first process). A section-backed surface maps GPU backing twice, once
for the placeholder and again for VidMm's pages, as standard surfaces do. This was not compared with the creation
of an unshared texture. The host RPC latency behind it is card #13.

### Copy-free

The consumer's clear reaches the producer's resource although neither process copies one surface to the other, so
both use one backing. `osvgpu_open_resource` only builds a descriptor: it takes no lock and copies nothing (source
reading). The `CopyResource` calls in the tests read results back into staging textures to check them. CPU access
to a shared surface now maps VidMm's pages without the `Cached` flag; its speed was not measured.

### Present regressions

The 14 `osvgpu-d3d10-present-test.exe` modes listed in `g03-present-copy-path-20261129.md` exit 0 on this trial.

### Flip-model swap chains (card #4)

Flip-chain buffers are shared with DWM, so this was also why they showed grey. See card #4.

## What the miniport checks (card #32)

The miniport cannot tell whether an allocation will be shared. `DxgkDdiCreateAllocation` receives
`DXGK_CREATEALLOCATIONFLAGS`, which defines `Resource` and 31 reserved bits, and the sharing-related fields of
`DXGK_ALLOCATIONINFO` are outputs (WDK 10.0.26100 `d3dkmddi.h`). It therefore takes a zero `user_address` as
section backed only when `Flags.Resource` is set, which every shared surface has. Outside a resource the same
description is refused as an ordinary allocation without an address.

A private resource that carries a zero `user_address` is still accepted (follow-up card #36); D3D runtime resources
set `Resource` whether shared or not. The UMD sends that description only for shared surfaces. Another caller gets
no existing memory through it. `check_backing` in the legacy allocation-formats harness runs the miniport's own backing
code with stand-ins for the page routines: fresh pages arrive holding old data and are cleared, no caller page is
probed or locked, and the allocation is reported neither `ExistingSysMem` nor `Cached`. An ordinary resource, the
control, locks the caller's pages and leaves their contents. The check fails if the clearing line is removed. That
the paging callbacks bind VidMm's pages to such an allocation, as they do for standard surfaces, is checked only as
source text.

Signed trial 5306 (main `8f71bb55` + this check; main has since gained changes to the miniport and UMD, cards #7
and #13, and the combination has not run natively), slot c03: `osvgpu-d3d11-shared-test.exe` `hardware`,
`hardware event`, the three format-share modes, `cross-process`, `producer-exit` and `producer-exit-rundown`
pass; `test_d3d11_shared_cost` passes for legacy, keyed and NT at 800x600; the four modes of the card #4 flip probe
pass 60/60. Code 0, one `dwm.exe`, no `Dwminit` exit.

## Offline checks

`make test` and `test_umd_draw.exe` (Wine) pass. The shared-lifetime and shared-view-layout fixtures now require
that a shared texture names no creator page, and check that initial data arrives through the lock.
The legacy allocation-formats harness gains cases for the section-backed description: linear RGBA8 and BGRA8 with a
zero address are accepted; with a GPU address, other layout flags or another format they are refused, and so is the
same description outside a resource (this case fails without the card #32 check).
