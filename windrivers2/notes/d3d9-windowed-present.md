# Windowed D3D9 `Present` on the HAL (card #82, unblocks #22)

Guest `d3d9.dll` 10.0.26100.9818 (SHA-256 `b5fe0ccd…ffaa2c`), `cdb` with
Microsoft's public `d3d9.pdb`. Everything here is behind
`OSVGPU_INTERNAL_D3D9_HAL=1`; the default is still 0.

## Why `Present` crashed

`CSwapChain::CreateWindowed` builds the front surface of the implicit swap chain
with the `CDriverSurface` constructor (flags `0x20`). At constructor `+0x17f` it
skips `DdCreateSurfaceFilter` when the per-adapter dword at
`[dev+0x4030] + ordinal*0x370 + 0x334` is nonzero and those flags have bit
`0x20`. On our adapter the dword was 1 (back buffer, flags `0x8`: created):

    CTORCHECK  sil=20  ordinal=1  [adapter+0x334]=1     (no DDCREATE follows)
    CTORCHECK  sil=8   ordinal=1  [adapter+0x334]=1     DDCREATE, HRESULT 0

`GetDX8HALCaps` writes it, once, at `Direct3DCreate9` (found with a write
watchpoint). With no 16 bpp display mode in the format list it is 1 if the
DirectDraw caps dword at adapter record `+0x150` has `0x02000000`
(`DDCAPS_NOHARDWARE`), and otherwise the inverse of its bit `0x40`
(`DDCAPS_BLT`). That dword is `D3DCAPS9.Caps` as the runtime holds it: ours was
`0x80000000`. `PresentMain` later locks the surface that was never created.
(`GetDX8HALCaps` has a second path, for a list with a 16 bpp display mode, that
leaves the dword 0; not tried.)

## What the driver does now

1. `D3DCAPS9.Caps = 0x40`. The dword becomes `0x80000040` and the flag 0.
   Setting only this bit (from the debugger first, then from the driver) removes
   the crash. The runtime then takes the DWM path:
   `PresentMain` → `DdBltLH` → `OpenRedirectionSurface` → `OpenResourceLH`.
2. `pfnOpenResource`: with it null, that path calls address 0. The surface is the
   miniport's standard allocation (`osvgpu_umd_standard_desc`, BGRA8), one
   allocation, no resource private data.
3. `pfnPresent1` with `Flags.Blt`, one source and a destination: `pfnPresentCb`
   with both allocations. The miniport's `Present` blit does the copy.
4. The back buffer's allocation must be BGRA8, which HAL render targets are on
   main since cards #19/#21. Found while this was still built on c86d5e09, where
   an X8R8G8B8 target was stored as BGRX8: `Present` returned `S_OK` and the
   window did not change, while an A8R8G8B8 back buffer on the otherwise
   identical UMD was shown. The miniport's `osvgpu_wddm_twod_surface` accepts
   only RGBA8/BGRA8 (read from the code), and its refusal did not reach the
   application. A BGRA8 D3D11 blt-model window was the control and was shown.
   Card #87 changed the miniport: the offline replay shows that this `Present`
   returned `STATUS_INVALID_HANDLE`, and a blit now reads BGRX8 through the 2D
   engine's `X8R8G8B8` source format. BGRX8 is still refused as a destination.
   One native run with a scratch UMD that kept X8R8G8B8 targets BGRX8 showed the
   four colours (4/4). The alpha written to the destination was not read back.

## Native check

`tools/d3d9_window_present.cpp`, run as the logged-on user on a round child: a
320x240 popup window on the vGPU output, a GDI fill as capture control, then four
colours, each `Clear` + `Present` (three frames), read back from the screen.

## Window operations (card #22, first step)

`tests/test_d3d9_window_ops.cpp` (`make d3d9-window-ops-test`) runs one
operation per process, so that a crash in one does not hide the others, and
reads each window back from the screen. `--warp-reference` runs the same step on
adapter 0 to check the test's expectations.

Run once as the logged-on user: signed trial 2026.11.29.5222 (main `905cadde`,
which has the 2D pitch fix of card #95; switch on), slot c02. Adapter 0 passed
all nine steps, and the host logged no Xid. On our adapter:

| Step | What it does | Result |
|---|---|---|
| `draw` | one pre-transformed triangle, then `Present` | pass |
| `reset` | `Present`; `Reset` 320x240 to 400x300, then to 200x150, the window resized each time | pass |
| `swapchain` | an additional swap chain on a second window, and the implicit one | pass |
| `backbuffers` | two back buffers, five colours | pass |
| `interval` | `D3DPRESENT_INTERVAL_ONE`; only the picture is checked, not the timing | pass |
| `ex` | `CreateDeviceEx`, `PresentEx` | pass; `CheckDeviceState` and `ResetEx` were called without error |
| `stretch` | a 160x120 back buffer in a 320x240 window | **fail**: the window stays black and no call fails (fixed by card #108, below) |
| `query` | event, occlusion and timestamp queries | **fail**: `CreateQuery` returns `NOTAVAILABLE` |
| `flipex` | `D3DSWAPEFFECT_FLIPEX` | **fail**: `CreateDeviceEx` returns `NOTAVAILABLE` |

Before the fix of #95, `reset` made the host log Xid 69
(`notes/twod-linear-pitch-20261130.md`). No driver change is part of this step. Each result is from one run. `reset` resizes with no
default-pool resources of the application alive, and nothing here loses a
device.

## Event queries (card #106, first piece)

The adapter reports one query type, `D3DDDIQUERYTYPE_EVENT`. `Issue(END)` queues
a new CPU event on the context (`pfnSignalSynchronizationObject2Cb`,
`EnqueueCpuEvent`); the driver submits every command as it is made, so the event
follows all earlier work. `GetData` returns `S_FALSE` until it is signalled. A
new `End` uses a new event, so an earlier signal cannot satisfy it.

Run once as the logged-on user: signed trial 2026.11.29.5223 (main `5c5732e7`
with the step above and this change, switch on), slot c02. The `event` step
(eight rounds of sixteen clears, `Issue`, then `GetData` with
`D3DGETDATA_FLUSH` until signalled) passed 8 of 8 on our adapter and on adapter
0. It checks that the query completes and returns `TRUE`, not that it completes
no earlier than the GPU's work; that ordering rests on the context signal, and
the offline test checks only that the driver waits for it.

Occlusion and timestamp queries are still refused: they need reports from the
GPU that the driver does not have. So the `query` step still fails.

## Stretched Present (card #108)

The miniport refused a `Blt` Present whose source and destination rectangles
differ in size, so a window larger or smaller than the back buffer stayed black
while every call succeeded. It now stretches such a blit with the 2D engine,
point sampled: destination pixel `i` takes source pixel
`floor((i + 1/2) * source / destination)` on each axis. The blit packet already
carried a 32.32 step and source start; only those values differ from a 1:1
copy, and the packet keeps its size and address positions. Each dirty rectangle
starts at its own place in the source. A scale that shrinks an axis more than
16 times or grows it more than 64 times, and a stretch onto its own pages, are
refused as before. This is a miniport change, so it applies to any `Blt`
Present with unequal rectangles, not only Direct3D 9's.

Native, signed trial 2026.11.29.5144 (`3a0d3965` plus this change), slot c01,
one boot, D3D9 switch on: the new window-test step `stretchmap` fills the back
buffer with one-pixel lines and blocks and compares every window pixel with that
rule, for 160x120 shown at 320x240 and at 280x200, and 320x240 shown at
200x150. No pixel was wrong. Where a pixel's centre falls exactly between two
source pixels (8000 and 10800 pixels of the last two sizes) either neighbour is
accepted. The steps `stretch`, `draw`, `reset`, `swapchain`, `backbuffers`,
`interval` and `event` passed on the same boot, a pass of shell use kept one
`dwm.exe` with no application error or hang, and the host logged no new Xid.
The filter that other drivers use for a stretched Present was not compared; this
one never blends neighbouring pixels.

## Timestamp queries on hardware (card #137, 2026-11-30)

The timestamp, disjoint and frequency queries of card #114 (merge `abc2182d`)
ran natively once: trial 2026.11.30.6201 from `d6df4d37` with
`OSVGPU_INTERNAL_D3D9_HAL=1` (miniport and user-mode driver), slot c02, base
b0004, vGPU as the only display. `test_d3d9_window_ops timestamp` passed in two
processes, two rounds each: frequency 1,000,000,000, disjoint `FALSE`, three
times in order, and the 200 ms sleep measured 0.209, 0.214, 0.213 and 0.213 s.
The host logged no new Xid and the guest no bugcheck or display reset. So the
`NV9097` report semaphore with the timer works on this hardware.

- There is no outside reference any more. With no emulated VGA the only D3D9
  adapter is the vGPU, so the card's run on "adapter 0"
  (`--warp-reference`) was a second run on our driver.
- The time between the first two stamps (64 clears) was 0.327, 0.108, 4.177 and
  0.032 s. The 4.18 s round was not examined; nothing logged a reset.
- **It did not show again in eight rounds (card #143, 2026-11-30).** The step now
  also prints CPU times around the same span. One boot on c01 (base b0004, signed
  trial 2026.11.30.6113 from `bd02b556` plus this test change,
  `OSVGPU_INTERNAL_D3D9_HAL=1`; the driver has changed since the run above), the
  step run in four processes: GPU span 0.104 to 0.190 s. In every round it fitted
  in the CPU time from just before the first stamp's `Issue` to the second
  stamp's data, which was 0.4 to 9.0 ms longer, so in these rounds the stamps
  agreed with the CPU clock. Issuing the 64 clears took 20 to 77 ms (longest
  single `Clear` call 0.8 to 18.6 ms); the first stamp's data came as soon as
  they were issued, and the rest was the wait for the second. **The 4.18 s round
  stays unexplained:** whether it was wall time, and where it went, is not known.
  If it comes back, the new lines say whether it was wall time and whether it
  went into issuing or into waiting. No bugcheck, display event or host Xid
  (`journalctl -k` over the run).

## Occlusion queries (card #135, 2026-11-30)

Every process's draws go through one graphics channel, so a samples-passed
counter enabled at `Begin` and read at `End` would also count other processes'
pixels, the desktop compositor's among them. The counter therefore covers one
draw at a time, inside that draw's own push buffer.

- While any occlusion query is between `Begin` and `End`, each draw goes behind
  an `OSVGPU_WDDM_COMMAND_COUNTED_DRAW` (50) header, with one more, writable,
  allocation at the end of its list: a ring of 4096 reports of 16 bytes. The
  header names the report. The `COPY_COLOR` that fills a depth-tested draw's
  tiled target stays an ordinary packet.
- The miniport sends the ordinary draw packet (`DRAW` or `TEXTURED_DRAW` only)
  through its usual path and puts the counter around the methods that path
  writes: zero and enable before them; after them wait for idle, write
  `ZPASS_PIXEL_CNT64` to the report, disable. These are 11 words, with
  one-word immediate methods where the value fits, so that the longest batched
  draw (900 words) still fits the 912 below the channel's semaphores.
- The driver numbers the counted draws. A query remembers the numbers between
  its `Begin` and `End`, so queries may overlap. `GetData`, once the context has
  passed the query's `End`, adds those reports. When all 4096 reports are taken,
  the next counted draw first waits for the context and moves every report into
  the queries that own it. `GetData` does not free reports, so a program waits
  for the GPU once per 4096 counted draws, across frames, inside a draw call.
- The driver writes a value no draw can reach into a report before submitting.
  A report that still holds it after the context has passed makes the query
  fail with `E_FAIL`: never a wrong count.
- A miniport that takes the packet sets `features3` bit `0x02000000`; without it
  the adapter reports no occlusion query. Both are in builds with
  `OSVGPU_INTERNAL_D3D9_HAL=1` only.

Offline: the miniport replay (`counted_draw` in `test_wddm_c6_callbacks.c`)
compares the DMA words and the refusals; `check_occlusion` in
`test_umd_d3d9_context.c` submits real draws, shaders compiled by the compiler
under test, to a stand-in for the GPU. `test_d3d9_window_ops occlusion`
compares counts that the rasterization rules fix.

**On hardware (card #176, 2026-11-30).** Slot c01, base b0004, signed trial
2026.11.30.6110 from `6ad97a38` with `OSVGPU_INTERNAL_D3D9_HAL=1` for the
miniport and the user-mode driver, cold boot, one run of each step. `occlusion`
passed, every count exact: 0 for a `Clear` alone, 8000, 400 (a rectangle half
outside the target), 11600 and 1700 for two overlapping queries, 4000 with the
alpha test, 8000, 0 and 4000 with the depth test, and 80000 and 1600 for a query
around 5000 draws, which goes past the 4096 report slots, and one around its
first 100. `query` passed (event, occlusion around a `Clear`: 0, timestamp). The
device stayed, with no bugcheck, no display event and no host Xid. These draws
are untextured; textured ones are card #190, below.

**Textured draws (card #190, 2026-11-30).** The same step now also counts draws
that sample a 16x16 `A8R8G8B8` texture with point filtering, each a 128x64
rectangle whose alpha is 255 in some texel columns and rows and 0 elsewhere (by
the driver's code these go out as counted `TEXTURED_DRAW`s; the packets were not
traced). Slot c01, base b0004, signed trial 2026.11.30.6119 from `15bcc4a6` with
`OSVGPU_INTERNAL_D3D9_HAL=1` for the miniport and the user-mode driver, cold
boot, `occlusion` once. It passed, every count exact; D3D9 has no reference
adapter on the guest, so the expected values are computed from the shapes:

| Draws in the query | Samples |
| --- | --- |
| textured, no alpha test | 8192 |
| alpha test (`GREATER` 0x80) on texture alpha, 5x3 texels pass | 480 |
| the same with `LESS`: the other texels | 7712 |
| alpha = texture x diffuse, diffuse alpha 0xc0, `GREATER` 0x80 | 480 |
| the same with diffuse alpha 0x40 | 0 |
| alpha test (12 texel columns pass) behind an occluder over the left 64 pixels, depth test | 2048 |
| a textured and an untextured draw | 8292 |

The earlier untextured counts passed again. The device stayed, with no minidump,
bugcheck, application error or display event, and the host's `journalctl -k`
over the session has no Xid. Not covered: filtering other than point, other
texture formats, mip levels, `DrawIndexedPrimitive`.

## Not done

Flip-model and full-screen presents, the flip and discard swap effects as flips,
whether present intervals are honoured, dirty rectangles, lost-device handling,
shared resources, and the vGPU as the only display.
`DDCAPS_BLT` claims DirectDraw blits. `pfnBlt` does not do everything that
claims.

## Why `flipex` gets `NOTAVAILABLE`: our driver refuses the back buffer (card #169, 2026-11-30)

Slot c03, base b0004, signed trial 2026.11.30.6312 (`main` at `93af644a` plus the
trace line described below, `OSVGPU_INTERNAL_D3D9_HAL=1`, `OSVGPU_DDI_TRACE=1`),
`test_d3d9_window_ops`, steps `ex` and `flipex`, as the signed-in user. Guest
`d3d9.dll` 10.0.26100.9818, SHA-256 `b5fe0ccd…ffaa2c`, as above. Without a
debugger `ex` passed and `flipex` failed with `CreateDeviceEx` = `0x8876086a`.

**The runtime asks the driver for the flip-model back buffer, and
`create_resource2` refuses it.** Until this card the function traced a call only
after its early returns, so a refused call left no line. It now writes one on
entry. The `flipex` trace ends with that line, its only `CreateResource2`; the 41
lines before it match the first 41 of the `ex` trace apart from the process ID.
Under the HAL switch the older `pfnCreateResource` is not in the function table,
so this is the only create call the runtime can make.

| | `ex` (first such call, succeeds) | `flipex` (the only call, refused) |
| --- | --- | --- |
| `Format` | `0x16` (`X8R8G8B8`) | `0x16` |
| `Flags` | `0x00001081`: `RenderTarget`, `NotLockable`, `DiscardRenderTarget` | `0x00010881`: `RenderTarget`, `NotLockable`, `SharedResource`, `Texture` |
| `Flags2` | 0 | `0x00000008`: `IsDisplayable` |
| `SurfCount` | 1 | 1 |

`create_resource2` returns `D3DERR_NOTAVAILABLE`, the code the application gets,
for any non-zero `Flags2`. The return itself is not traced; it follows from the
code and these arguments. The runtime's side agrees. Under `cdb`, a breakpoint
at `d3d9!CDriverSurface::CDriverSurface+0x270`, the branch taken on the stored
result of the surface-create call, read 0 and then `0x8876086a` for `flipex`,
and 0 all four times for `ex`. A negative result there jumps to the code that
records "Failed to create driver surface". That message, "Failed to unbind
swapchain from DWM." and the ones after them appeared for `flipex` in an earlier
run of this card (trial 2026.11.30.6311) with a breakpoint on
`d3d9!D3DRecordHRESULT`; they report the failed call and what followed from it.

**A second refusal is behind the first one (by the code, not run).** With
`Flags2` allowed, `create_render_target` would still refuse these `Flags`: under
the HAL switch it turns a render target that is also a texture into
`RenderTarget` with `NotLockable`, keeps `SharedResource`, and accepts only
`RenderTarget` with `NotLockable`. The driver has no path that creates a shared
D3D9 resource.

**What a flip-model present needs from the driver, as far as shown:** a
`CreateResource2` that accepts `IsDisplayable` together with a render target that
is also a texture and shared. **Not established:** what comes after that call
succeeds: whether DWM can open a buffer made this way, how many further create
calls follow (the test asks for two back buffers and one call was made before the
failure), and what the present path then needs. The pool, multisample type and
rotation of the refused call were not traced. Nothing was changed to accept the
call, and no flip-model present has run.

**Run health.** One installed child. The checks after the traced runs and at the
end showed Code 0 and no minidump, `MEMORY.DMP`, bugcheck 1001, display 4101 or
application fault. The host's kernel journal for the whole session (18:47:23 to
18:52:11, 50 kernel lines) had no `NVRM: Xid` line; the same search over 16:25
to 16:26 finds that day's Xid 31.

## FLIPEX: the back buffer is accepted, the present is refused (card #210, first piece, 2026-11-30)

**Change.** Behind `OSVGPU_INTERNAL_D3D9_HAL`, `create_resource2` accepts the one request card #169 saw: `Flags2`
exactly `IsDisplayable` (`0x8`), `Flags` `0x00010881`, one surface. `create_render_target` makes it a shared surface:
no system memory, `user_address` 0 and the plain linear BGRA8 description as the allocation's private data, which
the miniport backs with VidMm's section pages; the D3D10/11 driver passes the same for its shared surfaces.
`release_backing` gives such an allocation back although the driver has no pages for it. Any other request with a
second flag word stays refused. **Not behind that switch:** a second entry trace line, `D3D9CR2 w h pool ms rotation`,
logs what #169's did not. Like the first, it is gated by `OSVGPU_DDI_TRACE` only (off by default).

**Offline.** `test_umd_d3d9_context` (`check_flip_back_buffer`): eight other requests refused before an allocation, a
failed allocation, an allocation without a handle (the rollback gives it back), a plain destroy, a synchronous destroy
after a clear, and `DestroyDevice` with the buffer alive. It fails when the rollback forgets that there are no pages,
and when any `Flags` are accepted.

**Guest.** Signed trial 2026.11.30.6126 (`main` at `1d51f0bf` with this change, `OSVGPU_INTERNAL_D3D9_HAL=1`,
`OSVGPU_DDI_TRACE=1`), slot c01, round r0009, one traced cold boot: `test_d3d9_window_ops ex`, then `flipex`.

- `ex` (control): `PASS ex failures=0`.
- `flipex`: **`CreateDeviceEx` now returns `S_OK`** (it returned `0x8876086a`). The runtime made three back-buffer
  calls with the words above, `X8R8G8B8`, 320x240, pool 3 (local video memory), no multisampling, rotation 1
  (identity), and each succeeded; after `ResetEx`, three more.
- **Then every `PresentEx` returned `0x8876086a`** (6 of 6), and the window never showed the colour: `FAIL flipex
  failures=8` (the 6 calls and 2 picture checks). The driver's `Present1` had one source and `Flags` `0x1` (`Blt`),
  interval 0, and the process's trace (103 lines) shows **no successful open**: none of its lines names an open.
  `open_resource` writes `D3D9OpenResource` only after it accepts an open, and its refusals return without a line, so
  **a call that it refused is not ruled out.** Without a successful open no destination is an opened one. So, by the
  code, `present_copy` answers `D3DERR_NOTAVAILABLE` to such a call only with a null source array, **no destination**
  or a non-zero subresource index (a destination it does not accept would be `E_INVALIDARG`). **Which of these was not
  traced.** That is the next missing requirement (card #241, which also has to trace entry to `open_resource`, before
  any refusal).
- **Whether DWM can open a buffer made this way is still unknown:** nothing was presented, and `dwm.exe`'s trace shows
  no successful open of another driver's 320x240 surface (its two 320x240 opens are standard surfaces) and no
  rejected-open line.
- `ResetEx` returned `S_OK` and the device was released with no references left. No other process's trace has a
  flip-buffer request.

Code 0 before and after, no minidump, bugcheck 1001, application error or display or TDR event. `journalctl -k` on
the host (27 kernel lines, watched during the run) had no `NVRM: Xid`. No memory pressure. No taskbar is visible in
the screenshots after logon, including the one taken after `ex`, before `flipex` ran; that was not investigated. (Card #298
later examined the missing task bar: `d3d9-taskbar-ddi-trace-20261201.md`.)

## FLIPEX: the refused `Present1` has no destination (card #241, first piece, 2026-12-01)

**Change: trace lines only, no change of behaviour.** In a build with `OSVGPU_INTERNAL_D3D9_HAL=1` and
`OSVGPU_DDI_TRACE=1`, `open_resource` writes `D3D9OpenResourceEntry` on every entry, before any refusal (allocation
count, the first allocation's private data size and first word, and whether it has a handle), and `present1` writes
`D3D9Present1Args` before its existing line. Its four words are: the destination (bit 0 `hDstResource` given, bit 1 a
resource of this device, bit 2 opened), the first source (bit 0 given, bit 1 a resource of this device, bit 2 with an
allocation, bit 3 opened), the source's subresource index and the destination's. The trace labels are cut to 32
characters in the log. Without those switches neither line is compiled.

**Guest.** Signed trial 2026.11.30.6410 (`main` at `27906a58` with this change, both switches), slot `c04`, round
r0009, one traced cold boot: `test_d3d9_window_ops ex` (control), then `flipex`, as the signed-in user.

| | `ex` (passes) | `flipex` (fails, 8 checks) |
| --- | --- | --- |
| `D3D9OpenResourceEntry` lines in the process's log | 1: one allocation, 40 bytes of private data starting `0x5347564f` (the miniport's standard-surface magic), with a handle; the open succeeded | **none** |
| `Present1` calls | 6, each `S_OK` | 6, each `0x8876086a` |
| Flags, sources, interval | `0x1` (`Blt`), 1, 0 | the same |
| Destination word | 7: given, known, opened | **0: `hDstResource` is zero** |
| Source word, subresources | 7, 0 and 0 | 7, 0 and 0: given, known, with an allocation, not opened |

- So in this run **the runtime asked `flipex`'s device to open nothing** (the section above could not rule out a
  refused open), and each `Present1` named as the source a resource of this device that has an allocation and was not opened (inferred to be
  the driver's own back buffer; the trace does not record which resource) and **no destination**. By the
  code, that alone makes `present_copy` answer `D3DERR_NOTAVAILABLE`: it requires a destination. A destination alone
  would not be enough: a later check also requires an opened one, and nothing shows that any change makes it pass.
- Run health: after `ex`, after `flipex` and at the end, Code 0, no minidump, bugcheck 1001, display 4101,
  unexpected shutdown or application error. A live `journalctl -k -f` watch ran during both parts of the session
  (install; boot and test, the guest off between them); it and `journalctl -k` over the session (69 lines) showed no
  `NVRM: Xid`. No memory pressure.

**The next requirement is not shown.** From the code only: the D3D10/11 driver already makes flip-model presents
with no destination (`osvgpu_dxgi_present_impl` calls the runtime's present callback with `hDstAllocation` 0, after
waiting for the source's rendering unless the source is a scanned primary). The D3D9 path would need the same through
`pfnPresentCb`. The miniport's `Present` refuses packets with the `Flip` or `RedirectedFlip` flags (an MMIO flip
without a DMA buffer aside), and its blit needs a destination. Whether Windows calls the miniport at all for such a
present, with which flags, and whether DWM then opens the buffer are unknown. Nothing here was changed to try it
(card #269, next section).

## FLIPEX presents on a guest (card #269, 2026-12-01)

`flipex` passes in a build with `OSVGPU_INTERNAL_D3D9_HAL=1`. **Change**, all behind that switch, in two pieces:

1. **D3D9.** A `Blt` present with one source and no destination, whose source is a flip chain's shared back buffer, is
   sent on: the buffer is locked read-only and unlocked, which waits for the work that draws into it, then
   `pfnPresentCb` gets the buffer as `hSrcAllocation` with `hDstAllocation` 0. A failed lock presents nothing. Every
   other present without a destination is refused as before.
2. **Direct3D 10/11 and the shared texture header.** DWM samples that buffer through a `B8G8R8X8_UNORM` view: it is
   `X8R8G8B8` to Direct3D 9, while #210 describes the allocation as BGRA8. The user-mode driver now accepts that view
   (shader resource only, UNORM only) of a linear BGRA8 surface opened with the driver's own private description. The
   flip buffer is one; a Direct3D 10/11 shared surface of that format opened by another device counts too. The draw
   packet carries the view's format, and `osvgpu_resource_view_header` encodes it as a BGRX8 surface, whose alpha reads
   as one. The miniport checks sampled views with the same function, so it is built with the change too. In that
   function the new case tests only the allocation's format and flags and that the view's first and count are 0:
   nothing in it tells such a surface from any other allocation of that format and flags (read from the code; no
   miniport case was run, and the miniport was not fully audited). No feature bit was added: an older miniport would
   refuse such a draw, and the two drivers ship in one package.

**Default builds:** with the switch off the code is not compiled. Built with and without the patch, the miniport
differs in one byte (the PE time stamp); the user-mode driver differs in its time stamp, its checksum and 71
instructions that differ only in a line number, moved by the lines added to two source files: 58 load it into `%edx`
(by 3) and 13 into `%r9d` (2 by 3, 11 by 17).

**With the first piece alone, DWM crashed.** Signed trial 2026.11.30.6136 (`main` at `f1259e6f` with the staged tree
`676f3900`, `OSVGPU_INTERNAL_D3D9_HAL=1`, `OSVGPU_DDI_TRACE=1`), `c01`, one traced boot: `ex` passed. In `flipex` the
trace has **7** `Present1` calls with no destination for the test's 6 `PresentEx` calls; all 7 waited with status 0
and returned 0, and where the seventh came from was not found. The window was black at both pixel checks (`FAIL
flipex failures=2`), and `dwm.exe` crashed twice (`dwmcore.dll`, code `0xc00001ad`, 15:27:22 and 15:28:01). The
console picture taken after `flipex` (15:28:09, after the second crash) is completely black. Each of the two DWM
traces that stop there had opened three 320x240 buffers (origin 2) and asked for a view of format 88 on a surface of
format 87, which the driver refused (one `SrvAsk` line, answer 0). The crash events were read from the same child in
one more boot with no workload.

**Both pieces.** Trial 2026.11.30.6137 (same base and switches, staged tree `1735120e`: this change without this
section), `c01`, base `b0004`, one traced boot, each step once, as the signed-in user:

- `ex` (control): `PASS ex failures=0`. `flipex`: **`PASS flipex failures=0`**; both colour checks, a `BitBlt` of the
  screen over the window with `CAPTUREBLT`, have 0 of 76,800 pixels wrong. The test binary is #241's.
- In the `flipex` process's trace: 6 `Present1` calls with no destination, each waited with status 0 and returned 0.
- **One `dwm.exe` trace for the whole boot.** It opens the three 320x240 buffers (origin 2; it opens other origin-2 surfaces too), and DWM asked for the format-88 view
  three times (six `SrvAsk` lines: each view writes one at the size query and one at creation), all accepted; no
  rejected view line. The trace does not record which buffer each view is on.
- No application error event, minidump, bugcheck 1001 or display or TDR event at any reading; code 0.
- The console pictures of these HAL and trace boots show **no task bar** at boot, and a black strip in its place after
  `ex`, before `flipex` ran, in both sessions (#210 saw no task bar either). Not examined.

**Run health.** A live `journalctl -k -f` watch ran during each session and the read-back boot. `journalctl -k` over
the first session and read-back boot (15:24:15 to 15:30:30, 70 kernel lines) and over the second session (41 lines)
has no `NVRM: Xid`; the same search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. No memory pressure. The
child was reset to the base and shut off.

**Limits:** one run of each trial, with one windowed `X8R8G8B8` chain. That the missing view caused the DWM crashes
rests on the refusal just before each crashing trace ends and on the one run with both pieces. That the lock waits for
the drawing relies on `LockCb`: the offline mock shows only the order, and the guest runs do not show whether the wait
mattered. No replay runs the miniport accepting the new view; the host test covers the shared function.

**Not tested:** an `A8R8G8B8` flip chain, a full-screen one, presentation intervals and present statistics, other
applications, and the miniport's side of these presents (whether Windows calls its `Present` was not recorded). (The `A8R8G8B8` chain ran later: next section.)

## An A8R8G8B8 flip chain on a guest (card #297, one piece, 2026-12-01)

`test_d3d9_window_ops` has a new step, `flipex-argb`: the `flipex` step with an `A8R8G8B8` back buffer format (a
windowed chain of two back buffers, 320x240, cleared with alpha 255). It **passes** in an
`OSVGPU_INTERNAL_D3D9_HAL=1` build: `PASS flipex-argb failures=0`, and both colour checks, a `BitBlt` of the screen
over the window with `CAPTUREBLT`, have 0 of 76,800 pixels wrong. No driver source changed for it.

- Signed trial 2026.11.30.6141 from `main` at `dbc89d67` plus this test change (tree `f9602cee`),
  `OSVGPU_INTERNAL_D3D9_HAL=1`, `OSVGPU_DDI_TRACE=1`; the build script recorded the source in the package log. Test
  program SHA-256 `36935390d942becd62a3616462412255f8e6ee8c594d90d0a88a3bb86b92b934`; the copy in the guest, hashed
  in the guest, is the same.
- `c01`, round r0009, base `b0004`. **Three starts** (host time, UTC+2):

| Time | Step |
| --- | --- |
| 16:26:37 | child reset (reset 74) |
| 16:26:38 | start 1, release driver 6000: **the domain shut itself off after 5 s** |
| 16:26:43 | start 2, release driver 6000: agent up at 16:27:03; 6141 installed at 16:27:48 |
| 16:27:53 | clean stop, shut off at 16:28:03 |
| 16:28:03 | start 3, the one traced test boot on 6141: agent up at 16:28:21 |
| 16:30:32 | clean stop, shut off at 16:30:44 |
| 16:30:58 | child reset (reset 75) |

- On the test boot, each step once, as the signed-in user: `ex`, `flipex` (both controls, `X8R8G8B8`), then
  `flipex-argb`. All three pass.
- The `flipex-argb` process's trace shows its buffers created with Direct3D 9 format 21 (`A8R8G8B8`; the `flipex`
  process: 22) and 6 `Present1` calls with no destination, each of which waited with status 0, as in `flipex`.
- **DWM asked for no new view format.** The boot's one `dwm.exe` trace opens two sets of three 320x240 buffers of
  origin 2; going by the order of the steps (the lines do not name the owning process), they are the `flipex` chain's
  and then the `flipex-argb` chain's. The format-88 (`BGRX8`) view is asked for in three views (six `SrvAsk` lines), all
  between the two sets. Every other `SrvAsk` line, including all those after the second set, asks for format 87
  (`BGRA8`) on a format-87 surface; every `SrvAsk` line says accepted. The trace does not record which buffer a view
  is on, so which view DWM used for the `A8R8G8B8` buffers is not shown.
- Code 0, no minidump, bugcheck event, application error or display event. A live host Xid watch ran and saw
  nothing; `journalctl -k` from 16:26:37 to 16:30:52 has 27 lines and no `NVRM: Xid` (the same search over 2026-11-30
  16:25 to 16:26 finds that day's line). No memory pressure.
- Console pictures: no task bar at boot, after `ex` and after `flipex`; **the picture after `flipex-argb`
  (16:30:19) shows the task bar**, and none of the four shows a black strip. This differs from the #269 sessions
  (card #298; not examined).

**Limits:** one run, one windowed chain of two 320x240 back buffers (three 320x240 buffers in the trace), alpha 255 only: what the screen shows for an alpha
below 255 was not tested. **Still not tested:** a full-screen FLIPEX chain, presentation intervals and present
statistics, other applications, and whether Windows calls the miniport's `Present` for these presents.

## A8R8G8B8 chains with alpha below 255 on a guest (card #315, one piece, 2026-12-01)

**Result:** in windowed `A8R8G8B8` chains, with and without FLIPEX, back buffers cleared with alpha `0x80` and `0x00`
**showed on screen as the clear colour alone, not blended with the white window behind.** One counted boot with the
buffer readback, slot `c02`, `OSVGPU_INTERNAL_D3D9_HAL=1`. **No reference driver ran beside it, and no documentation
was checked for the expected result.** No driver source changed.

`test_d3d9_window_ops` has two new steps, `ex-alpha` (a `PresentEx` chain without FLIPEX) and `flipex-alpha`
(`D3DSWAPEFFECT_FLIPEX`, two back buffers). Each puts a white topmost window up (its screen pixels are checked), a
320x240 window over it, and presents four cases, alpha `0xff` (control), `0x80`, `0x00`, `0x80`, each with its own
colour. Before the third present of a case it reads the back buffer back (`GetBackBuffer`, `GetRenderTargetData`):
every pixel must hold the cleared alpha and colour. Then the screen over the window (`BitBlt` with `CAPTUREBLT`) must
show the colour alone.

- Both steps passed: all eight buffer checks and all eight screen checks had 0 of 76,800 pixels wrong. So the buffers
  did hold `0x80` and `0x00` when presented. The controls `ex`, `flipex` and `flipex-argb` passed on the same boot.
- **A first run without the readback also passed.** It could not tell this result from a driver that stored `0xff`
  in the buffer, so the readback was added and the guest run repeated.
- **Not shown: why.** These runs had no DDI trace, so which view DWM sampled the flip buffers through is not known.
  A `B8G8R8X8` view, whose alpha reads as one (#269 added the one DWM asked for), would also explain an opaque window
  (#297's trace saw only format-87 view requests after its `A8R8G8B8` chain's buffers were opened; it does not tie
  views to buffers).
  The readback shows the buffer as the application reads it, not what DWM sampled. A window set up to take per-pixel
  alpha was not tried.

**Runs.** Signed trial 2026.11.30.6241 from `main` at `3a026376` plus the first version of this test change (tree
`22038bd1`), `OSVGPU_INTERNAL_D3D9_HAL=1`, no DDI trace; the build script recorded the source in the package log. Both
runs installed that package; between the two test versions only `tests/test_d3d9_window_ops.cpp` differs. Each run:
round r0009, base `b0004`, the steps once each as the signed-in user, test program hashed in the guest (the same as the
host's: first run `0dc15425...`, second `cda5240c...`). Host times (UTC+2):

| Step | First run | Second run |
| --- | --- | --- |
| child reset | 17:17:29 (reset 50) | 17:22:12 (reset 52) |
| start 1, release 6000: **the domain went off during boot** | 17:17:29 to 17:17:35 | 17:22:12 to 17:22:18 |
| start 2, release 6000; then 6241 installed | 17:17:35, agent up 17:18:04 | 17:22:18, agent up 17:22:47 |
| clean stop of the install boot | 17:18:41 | 17:23:28 |
| start 3, the counted test boot on 6241 | 17:18:55, up 17:19:19 | 17:23:56, up 17:24:22 |
| three controls, then `ex-alpha` and `flipex-alpha` | 17:19:37 to 17:20:55 | 17:24:39 to 17:25:54 |
| clean stop, shut off by | 17:21:17 | 17:26:20 |
| child reset; shut off | 17:21:23 (reset 51) | 17:26:21 (reset 53) |

Health before and after the steps of each counted boot: code 0, no minidump, bugcheck event, application error or
display or TDR event. A live host Xid watch ran in each session and saw nothing. `journalctl -k` through each reset
(17:17:28 to 17:21:40: 49 kernel lines; 17:22:11 to 17:26:40: 40) has no `NVRM: Xid`; the same search over 2026-11-30
16:25 to 16:26 finds that day's Xid 31. No memory pressure.

**Still not tested** (card #333): a full-screen FLIPEX chain, presentation intervals and present statistics, which view
DWM uses for these buffers, a per-pixel-alpha window, other applications, and what the miniport sees of these presents.

## Present pacing and statistics on a guest (card #333, one piece, 2026-12-01)

`test_d3d9_window_ops` has a new step, `present-stats`: four windowed 320x240 chains, without FLIPEX and with it (two
back buffers), each at `D3DPRESENT_INTERVAL_IMMEDIATE` and `D3DPRESENT_INTERVAL_ONE`. On each it presents ten frames,
times 240 more `PresentEx` calls, reads `GetLastPresentCount` and `GetPresentStats` three times (at once, after ten
more presents, 500 ms later) and checks that a last colour reaches the screen. The FLIPEX devices are made with
`D3DCREATE_ENABLE_PRESENTSTATS`. It is a measurement: the step fails only on a failed create, clear or present call or
a wrong last colour. Slot `c02`, `OSVGPU_INTERNAL_D3D9_HAL=1`, no driver source changed. **Two guest runs; the figures
below are the second's, with the first's pacing in brackets.**

**Why there were two runs: my first version of the step was wrong.** It did not pass
`D3DCREATE_ENABLE_PRESENTSTATS`, which Microsoft requires before the statistics mean anything; I had written it
without reading that. All four chains answered `D3DERR_INVALIDCALL` to both calls, which says nothing about the
driver. I then added the flag to the FLIPEX chains and ran the guest again with the same driver package.
That second version also added the middle reading, after ten more presents: the first run read each chain twice, at
once and 500 ms later. Neither change touches the 240 timed presents, but run 2's FLIPEX chains have the flag and
run 1's don't.

**Pacing** (display 1280x800 at 60 Hz; presents per second over 240 calls; the host's load was not measured):

| Chain | Immediate | Interval one |
| --- | --- | --- |
| `PresentEx`, no FLIPEX | 200.8 (184.8) | 58.5 (57.2) |
| FLIPEX | 150.6 (141.7) | 61.6 (62.3) |

At interval one both kinds of chain ran near the refresh rate. **What holds the presents back** (runtime, DWM or
driver) **was not established.**

**Statistics, FLIPEX chains with the flag** (`PresentRefreshCount`, `SyncRefreshCount` and `SyncQPCTime` left out:
see below):

| Chain | Reading | `GetLastPresentCount` | `GetPresentStats` | `PresentCount` |
| --- | --- | --- | --- | --- |
| immediate | at once | 250 | `0x88760884` (disjoint) | 239 |
| immediate | after 10 more | 260 | `S_OK` | 239 |
| immediate | 500 ms later | 260 | `S_OK` | 248 |
| interval one | at once | 250 | `0x88760884` (disjoint) | 245 |
| interval one | after 10 more | 260 | `S_OK` | 253 |
| interval one | 500 ms later | 260 | `S_OK` | 259 |

- `GetLastPresentCount` is the number of `PresentEx` calls made (250, then 260).
- The first `GetPresentStats` answers `D3DERR_PRESENT_STATISTICS_DISJOINT`, as Microsoft says a first call does.
- `PresentCount` was behind the last present count in each successful reading (by 21 and 12, and by 7 and 1); not
  explained.
- **`PresentRefreshCount`, `SyncRefreshCount` and `SyncQPCTime` were 0 in all six readings.** Microsoft describes the
  last two as the vertical blank at which the present was submitted and about its time. An application that paces by
  these fields got nothing here. **The cause was not looked into.**

**The chains without FLIPEX** answered `D3DERR_INVALIDCALL` to both calls in both runs. **That is no evidence about
the driver:** they were made without the flag, and then the data is undefined by Microsoft's account. That account also
says that a windowed blt-model chain's statistics are all zero; it was not tried with the flag.

Source: Microsoft, "Direct3D 9Ex Improvements"
(`windows/win32/direct3darticles/direct3d-9ex-improvements` on learn.microsoft.com, fetched 2026-12-01, SHA-256
`5a19054360fc2fa7f27309f30441bd1142a9df89e236149f735959c72cbebd92`; not copied into the tree). It calls the method
`GetPresentStatistics`; the header's name is `GetPresentStats`. No reference driver ran beside ours.

**Runs.** Signed trial 2026.11.30.6242 from `main` at `e5f05423` plus the first version of this test change (tree
`b1951d3f`), `OSVGPU_INTERNAL_D3D9_HAL=1` (on the compile lines of the user-mode driver and the miniport in the package
log, which starts with the build script's source record); no DDI trace. Both runs installed that package. Round r0009,
base `b0004`, steps once each as the signed-in user: the controls `ex` and `flipex` (both passed, both runs), then
`present-stats` (passed both runs: no failed present, every last colour right). The test program was hashed in the
guest (first run `37df64aa...`, second `334db24b...`). Host times (UTC+2):

| Step | First run | Second run |
| --- | --- | --- |
| child reset | 17:48:00 (reset 54) | 17:52:42 (reset 56) |
| start 1, release 6000: **the domain went off during boot** | 17:48:00 to 17:48:06 | 17:52:43 to 17:52:49 |
| start 2, release 6000; then 6242 installed | 17:48:06, up 17:48:33 | 17:52:49, up 17:53:17 |
| clean stop of the install boot | 17:49:12 | 17:53:54 |
| start 3, the counted test boot on 6242 | 17:49:21, up 17:49:45 | 17:54:03, up 17:54:27 |
| `ex`, `flipex`, `present-stats` | 17:50:03 to 17:51:07 | 17:54:44 to 17:55:48 |
| clean stop, shut off by | 17:51:38 | 17:56:18 |
| child reset; shut off | 17:51:38 (reset 55) | 17:56:19 (reset 57) |

Health before and after the steps of each counted boot: code 0, no minidump, bugcheck event, application error or
display or TDR event. A live host Xid watch ran in each session. `journalctl -k` through each reset (17:47:59 to
17:51:39: 27 kernel lines; 17:52:41 to 17:56:20: 27) has no `NVRM: Xid`; the same search over 2026-11-30 16:25 to
16:26 finds that day's Xid 31. No memory pressure.

**Still open** (card #349, now card #364): the zero refresh counts and time, the blt-model statistics with the flag,
what paces interval one, a full-screen chain, DWM's view of `A8R8G8B8` buffers, a per-pixel-alpha window, other
applications and what the miniport sees of these presents.

## The zero statistics fields are written, and windowed intervals two to four are refused (card #349, one piece, 2026-12-01)

**Change: the guest test only.** `test_d3d9_window_ops present-stats` now fills `D3DPRESENTSTATS` with `0xA5` bytes
before each `GetPresentStats`, prints every field in hex with `SyncGPUTime`, and adds intervals two to four to both
kinds of chain; a refused create of one of those is a reading, not a failure.

**Run.** c03 (r0009 on `b0004`), signed trial 2026.11.30.6338 with `OSVGPU_INTERNAL_D3D9_HAL=1`, no driver source
changed, one boot after the install; the step ran once and passed (no failed present, every last colour right).

- **FLIPEX chains made with `D3DCREATE_ENABLE_PRESENTSTATS` (immediate and interval one):** in all six readings,
  `PresentRefreshCount`, `SyncRefreshCount`, `SyncQPCTime` and `SyncGPUTime` read 0, the first (disjoint) reading of
  each chain included. **The pattern was gone, so something wrote those zeros**; #333's zeros could not be told from
  unwritten fields. Who writes them (the runtime, DxgKrnl or from what the miniport reports) was **not** looked into:
  the user-mode driver's table has no call that returns these statistics.
- **Chains without FLIPEX (without the flag):** both statistics calls answered `D3DERR_INVALIDCALL` and the structure
  kept the pattern in all six readings. As #333 says, that is no evidence about the driver.
- **Intervals two, three and four:** `CreateDeviceEx` answered `D3DERR_INVALIDCALL` for every one, with FLIPEX and
  without, so **no windowed chain with them could be run.** Microsoft's `D3DPRESENT` page
  (`learn.microsoft.com/en-us/windows/win32/direct3d9/d3dpresent`, read 2026-12-01): "Windowed mode supports
  D3DPRESENT_INTERVAL_DEFAULT, D3DPRESENT_INTERVAL_IMMEDIATE, and D3DPRESENT_INTERVAL_ONE." Which layer refused was
  not established. Full screen was not tried.
- Pacing, over 240 presents each: without FLIPEX 195.2 a second immediate and 57.0 at interval one; with FLIPEX 144.0
  and 62.3 (one run; the host's load was not measured).
- `PresentCount` was again behind `GetLastPresentCount` in every FLIPEX reading.

Health: at the end of the test boot, no driver problem, minidump, bugcheck event, application error or display or TDR
event (the install boot was not read). A live `journalctl -k -f` guard ran in each boot; the host window 18:26:50 to
18:31:00 has 28 kernel lines and no `NVRM: Xid` (the same search over 2026-11-30 16:25 to 16:26 finds that day's one).
Three starts: the first after the reset shut itself off after 5 s. No memory pressure. c03 was left shut off and reset
to `b0004`.

The trial was built from `68a5a33f` plus the test change, before #345's change to `osvgpu_umd_d3d9_draw.inc`; the
step was `test_d3d9_window_ops present-stats`.

**Still open** (card #364): who writes the zeros, blt-model statistics with the flag, the lagging `PresentCount`, what
paces interval one, full screen and its intervals, why the FLIPEX window shows opaque and DWM's view of `A8R8G8B8`
buffers, a per-pixel-alpha window, other applications and what the miniport sees of these presents.

## Blt-model statistics with the flag: not available, and the structure comes back zeroed (card #364, one case, 2026-12-01)

**Change: the guest test only.** `test_d3d9_window_ops present-stats` also runs the chain without FLIPEX made with
`D3DCREATE_ENABLE_PRESENTSTATS` ("PresentEx+flag"), at the immediate and interval-one settings. #333 and #349 never gave
a chain without FLIPEX the flag.

**Result,** all six readings of the two new chains (three each: at once, after ten more presents, 500 ms later; at least
250 presents had been made):

| Call | Chain without the flag (as before) | Chain without FLIPEX, with the flag (new) |
| --- | --- | --- |
| `GetLastPresentCount` | `0x8876086c` (`D3DERR_INVALIDCALL`) | `S_OK`, **count 0** |
| `GetPresentStats` | `0x8876086c` | **`0x8876086a` (`D3DERR_NOTAVAILABLE`)** |
| `D3DPRESENTSTATS`, filled with `0xA5` first | still the pattern | **every field 0**, `SyncGPUTime` included |

Microsoft's "Direct3D 9Ex Improvements" article (the section above) says a windowed blt-model chain's statistics are all
zero. The fields here are zero and the count is 0, but `GetPresentStats` does not succeed; what the article says the
call returns was not re-read for this card, and **no reference driver ran beside ours.** Which layer answers was not
established: the user-mode driver's table has no call for these statistics. An application cannot take the zeros as
readings without looking at the result.

The FLIPEX readings were as #349 describes them: the refresh counts and times 0, `PresentCount` behind
`GetLastPresentCount` (239, 239 and 255 against 250, 260 and 260 immediate; 244, 254 and 258 at interval one).
Intervals two to four were again refused with `D3DERR_INVALIDCALL`. Pacing over 240 presents, immediate and interval
one: without the flag 180.1 and 57.1 a second, with it 178.1 and 59.8, FLIPEX 139.2 and 59.3 (one run; the host's load
was not measured).

**Run.** `c01`, round r0009, base `b0004`, signed trial 2026.11.30.6144 from `33dccf43` plus the test change (tree
`b34285fe`), `OSVGPU_INTERNAL_D3D9_HAL=1`; the build script recorded the source in the package log. One test boot after
the install: `ex` and `flipex` (controls, both passed), then `present-stats` (passed: no failed create or present, every
last colour right). The test program's copy in the guest, hashed in the guest, equals the build's
(`5d3e6d76...`). Starts (host time, UTC+2):

| Time | Step |
| --- | --- |
| 18:50:16 | child reset (reset 80) |
| 18:50:16 | start 1, release driver 6000: **the domain shut itself off after 6 s** |
| 18:50:22 | start 2, release driver 6000: agent up 18:50:42; 6144 installed 18:51:26 |
| 18:51:29 | clean stop, shut off by 18:51:59 |
| 18:51:59 | start 3, the one test boot on 6144: agent up 18:52:17 |
| 18:52:57 to 18:54:15 | `ex`, `flipex`, `present-stats` |
| 18:54:21 | clean stop, shut off by 18:54:41 |
| 18:54:59 | child reset (reset 81); shut off |

Health after each step: device OK, no minidump, bugcheck event or application error; no display event in the list at the
end. A live `journalctl -k -f` watch on the host ran during the session and saw nothing; `journalctl -k` from
18:50:16 to 18:55:01 has 59 kernel lines and no `NVRM: Xid` (the same search over 2026-11-30 16:25 to 16:26 finds that day's
one). No memory pressure.

**Still open** (card #364's list): who writes the FLIPEX zeros and who refuses these calls, the lagging `PresentCount`,
what paces interval one, full screen and its intervals, why the FLIPEX window shows opaque and DWM's view of
`A8R8G8B8` buffers, a per-pixel-alpha window, other applications and what the miniport sees of these presents.
