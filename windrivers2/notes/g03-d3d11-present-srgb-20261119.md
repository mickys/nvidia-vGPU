# G03 visible D3D11 sRGB presentation

On G03, WARP displayed the expected sRGB colors through HWND and attached
DirectComposition flip-sequential chains. The signed OSVGPU .330 driver
returned `S_OK` from both flip paths, but the desktop showed neutral gray on
both the VGA primary and the NVIDIA-owned secondary. A BGRA8 discard chain
displayed the same sRGB clears correctly on the NVIDIA output. This isolates
a visible flip presentation gap after the back buffer has been rendered.

## Reproduction

Build the native probe with
`make -C windrivers2 build/osvgpu-d3d11-present-srgb-test.exe`. Run it in
the active Windows console session. The program takes the backend
(`hardware` or `warp`), format family (`bgra8` or `rgba8`), and chain
(`hwnd` or `composition`), followed by a capture filename prefix. It places
the window on the primary display by default. Pass a display device such as
`\\.\DISPLAY2` after the prefix to select an attached monitor without
changing the desktop configuration.

The probe selects D3D feature level 10.1, logs the actual adapter LUID and
process UMD path, and creates a two-buffer UNORM flip-sequential chain with
a same-family sRGB RTV. The composition branch attaches the chain as the
content of a DirectComposition visual, sets the root on a visible HWND and
waits for the commit. Both branches clear and present two opaque frames with
`Present(1,0)`, check the device-removed reason and call `DwmFlush`. A GDI
screen capture samples five interior points and saves the full virtual desktop
as a BMP for each frame. The probe allows one unit of channel rounding. Use a
process deadline in the console launcher because the graphics and GDI calls
can block inside the sampling loop.

For diagnosis, append `readback` after the display name to stage and map
each back buffer before Present. The ordinary run omits that synchronization.
The `hwnd-discard` mode changes the HWND chain to one buffer with the
discard swap effect and uses the same sRGB clear and capture procedure.

## G03 results

The guest ran `2026.11.18.330` (`oem7.inf`) at Code 0 in console session 1.
The NVIDIA adapter was `10de:26b1`, LUID `00000000:00007284`. The process
loaded the UMD from the DriverStore package directory
`osvgpu-wddm.inf_amd64_6d78c80209ac3a78`. WARP matched the Microsoft Basic
Render Driver (`1414:008c`, LUID `00000000:0000716f`) with no OSVGPU UMD
loaded in the probe process.

| Frame | Linear RGB supplied to sRGB RTV | Expected captured RGB |
| --- | --- | --- |
| 1 | 0.25, 0.50, 0.75 | 137,188,225 |
| 2 | 0.75, 0.25, 0.50 | 225,137,188 |

The ordinary run exercised both RGBA8 and BGRA8 for each backend and each
flip path on each display. All 32 `Present(1,0)` calls and associated
device-removed and `DwmFlush` checks returned `S_OK`. The 16 WARP
captures matched exactly at all five points. All 16 NVIDIA captures read
`240,240,240` at every point.

| Display | Desktop rectangle | Center sample | WARP cases passed | NVIDIA cases passed |
| --- | --- | --- | --- | --- |
| VGA primary `\\.\DISPLAY1` | (0,0)–(1280,800) | (640,376) | 4/4 | 0/4 |
| NVIDIA `\\.\DISPLAY2` | (1280,0)–(2080,600) | (1680,276) | 4/4 | 0/4 |

DXGI confirmed that `DISPLAY2` was an attached output on the NVIDIA
adapter and that the probe window was on that output.

The separate hardware BGRA8 readback on `DISPLAY2` produced
`137,188,225,255` then `225,137,188,255` in all three chains.
All six presents returned `S_OK`. Both flip chains again showed
`240,240,240` on both frames. The discard chain showed
`137,188,225` then `225,137,188` at all five points and exited 0.
The identical bytes and discard result localize the failure to flip
presentation or compositor consumption. The opaque clears required no blending.

## Present trace

The private trace restricted DxgKrnl to the Present keyword and also recorded
DXGI. The three BGRA8 readback cases reproduced the same desktop results.
DXGI events 42/43 recorded two interval-one presents with return code 0 for
each process. The kernel events distinguish the handoffs.

| Case | PID | DxgKrnl event 215 model | DxgKrnl event 184 flags | Destination allocation in event 184 |
| --- | --- | --- | --- | --- |
| HWND flip | 3996 | 2 | `0x9000` | 0 |
| Composition flip | 2428 | 2 | `0x9000` | 0 |
| HWND discard | 6860 | 3 | `0x11081` | `0x40000600` |

Event 166 records a submitted 192×192 blit with source and destination
allocations for each discard frame. Both flip cases produced model 2
present-history tokens with a source allocation. The trace establishes
submission of those tokens. It leaves token consumption and the exact
failing callback unresolved. The miniport's explicit rejection of flip and
redirected-flip in its Present callback is a candidate for investigation.
The trace does not establish a call to that callback for either failed
case. A driver or capability change would require that attribution and a
validated implementation of the affected path. An initial, broader ETW
trace timed out before any probe logged a Present. Both private trace
sessions were stopped.

## Evidence and guest state

The local ignored `windrivers2/build/g03-present-srgb/` directory holds
`primary.zip`, `secondary.zip` and `diagnostic.zip`. They contain the
per-process logs and lossless PNG conversions of the 38 full-desktop BMPs.
The PNG center pixels were independently decoded and matched the logs.
`SHA256SUMS` records the archive hashes. `native-narrow.etl`, `narrow-events.txt` and
`trace-narrow-events.xmlfrag` hold the filtered trace and decoded fields.
All six host test binaries passed.

The two ordinary console runs captured identical monitor rectangles and
primary flags before and after. No display configuration was applied.
The live and persistent disk remained `g03-srgb-t3-7b476486.qcow2` with
`g03-sm41-candidate-326.qcow2` as its immediate backing file. The retained
.328 package remains the package rollback. The final check reported .330 at
Code 0, kernel Code Integrity enforcement 2 and user-mode audit 1. The
temporary console task was removed.
