# What DWM and the shell create (card #6, 2026-11-30)

Trace build 2026.11.29.5127 (main `947b6a92` plus the one-line request records in
this change), child `c01`, base `b0003`, host driver 535.309.01, desktop flipping
on. Two cold boots, each followed by the same scripted use as the logged-on user:
Start and search, Notepad, Explorer, Settings, Task Manager, Paint, Calculator,
Photos, Windows Terminal, Edge, window moves, sizing, maximize and minimize, a
title bar drag, Alt+Tab, Task View, Quick Settings, notifications, the desktop
menu, taskbar hover and the tray.

1. Both display adapters (primary: the emulated VGA, 1280x800).
2. The vGPU as the only display (800x600). Some steps stalled for 25-70 s here,
   cause not looked at (see card #56). DWM kept one process through both boots.

## Why the records are one line each

Threads of one process write the same log, so the older one-field-per-line
`ResourceCalc` records interleave: in a first capture 945 of 8735 (11%) did not
come out whole, and a mixed one can also look whole. A trace build now writes
`ResAsk`, `SrvAsk`, `RtvAsk`, `ResFailed` and `Opened` as one line each;
`umd_resource_requests::collect` collects them from the per-process logs of
`notes/logon-ddi-trace.md`.

## Result

56 logs, no malformed record. 20 processes made requests; DWM made 3173 resource
requests with 254 different descriptions. An accepted resource is asked about
twice, once by the runtime and once by `CreateResource`.

| Request | Records | Refused |
|---|---|---|
| Resource (`ResAsk`) | 11216 (490 different) | 0 |
| Creation failed after being accepted (`ResFailed`) | 0 | - |
| Render target view | 5860 | 0 |
| Shader resource view | 6418 | 2 |
| Shared resource opened | 430 | none rejected |

The two refused views are LogonUI's `R16_SINT` buffer view, one per boot, the
cause of its logon fault (card #38, fixed by card #2's change, not on main when
this was run).

- **Formats:** every texture is 2D `B8G8R8A8_UNORM` or `R8G8B8A8_UNORM`, single
  sample, one array slice. No sRGB, typeless, `A8` or block-compressed texture
  was asked for, by DWM or anything else here. Shader resource and render target
  views use the texture's own format. DWM's one buffer view is `R8_UINT`.
- **Sizes:** mostly not powers of two. The two that broke earlier builds are
  both asked for and accepted: 2080x800, and 1024x1 with 11 mip levels. The
  largest were 2304x1280 (DWM), 2275x1279 and 2048x1.
- **Mips:** only that 1024x1 texture has more than one level.
- **Alpha:** whether BGRA data is premultiplied is not part of a resource at
  this interface; blending is covered by `notes/d2d-states-20261130.md`.

Nothing was refused, so no admission change was needed.
`tests/test_umd_dwm_resources.inc` (in `test_umd_draw`) asks the size function
for 59 rows covering the 27 classes below.

"Fast path" here means created by this driver as asked: no refusal, no failed
creation, and so no retry or fallback by the caller. This capture does not
measure what using each resource costs (staging copies: card #9).

## Classes

Usage, bind and map flags as the user-mode driver receives them; "others" means
DWM did not ask for the class. Sizes: range, and the number of different sizes.

| Kind | Format | Usage | Bind | Also | Sizes | Requests | Seen in |
|---|---|---|---|---|---|---|---|
| buffer | - | default | vertex | initial data | 16-186 bytes (2) | 106 | DWM |
| buffer | - | default | index | initial data | 12-360 bytes (2) | 106 | DWM |
| buffer | - | default | constant | - | 16-4000 bytes (4) | 836 | DWM |
| buffer | - | default | constant | initial data | 16-272 bytes (4) | 128 | DWM |
| buffer | - | default | sampled | - | 524288-524288 bytes (1) | 102 | DWM |
| buffer | - | immutable | constant | initial data | 272-272 bytes (1) | 32 | DWM |
| buffer | - | dynamic | vertex | map write | 31920-1048576 bytes (6) | 428 | DWM |
| buffer | - | dynamic | vertex | map write, initial data | 144-144 bytes (1) | 32 | DWM |
| buffer | - | dynamic | index | map write | 16000-16000 bytes (1) | 32 | DWM |
| buffer | - | dynamic | constant | map write | 32-2080 bytes (7) | 362 | DWM |
| 2D | RGBA8 | default | sampled | initial data | w 50-87, h 15-31 (5) | 20 | others |
| 2D | RGBA8 | default | sampled+target | - | w 64-704, h 64-320 (6) | 60 | others |
| 2D | RGBA8 | default | sampled+target+present | misc 0x2 | w 512-800, h 160-544 (7) | 44 | others |
| 2D | BGRA8 | default | sampled | - | w 16-2080, h 8-800 (11) | 207 | DWM |
| 2D | BGRA8 | default | sampled | initial data | w 620-2275, h 300-1279 (3) | 22 | others |
| 2D | BGRA8 | default | sampled | initial data, 11 mips | w 1024-1024, h 1-1 (1) | 167 | DWM |
| 2D | BGRA8 | default | sampled+target | - | w 9-2048, h 8-1280 (74) | 1888 | DWM |
| 2D | BGRA8 | default | sampled+target | misc 0x2 | w 32-1664, h 12-1216 (28) | 110 | others |
| 2D | BGRA8 | default | sampled+target | misc 0x2, initial data | w 768-768, h 480-480 (1) | 6 | others |
| 2D | BGRA8 | default | sampled+target+present | - | w 144-800, h 20-600 (5) | 60 | DWM |
| 2D | BGRA8 | default | sampled+target+present | misc 0x2 | w 32-2304, h 32-1280 (27) | 274 | DWM |
| 2D | BGRA8 | default | sampled+target+present | misc 0x20000, primary flags 0x0 | w 800-800, h 600-600 (1) | 16 | DWM |
| 2D | BGRA8 | default | sampled+target+present | misc 0x20000, primary flags 0x1 | w 800-800, h 600-600 (1) | 32 | DWM |
| 2D | BGRA8 | default | sampled+target+present | misc 0x20002 | w 432-800, h 255-555 (8) | 92 | others |
| 2D | BGRA8 | immutable | sampled | initial data | w 1-1, h 1-1 (1) | 118 | DWM |
| 2D | BGRA8 | staging | none | map read/write | w 3-1642, h 4-1202 (94) | 5312 | others |
| 2D | BGRA8 | staging | none | map read | w 6-2048, h 1-800 (188) | 624 | DWM |

## Seen besides resources: draws the kernel refused

Nine draws across this capture and the first one (trial 5126) came back from
`RenderCb` with `E_INVALIDARG`: DWM (one in each capture), Paint, the Start menu
and Windows Terminal. The driver treats that as a lost device, so each process
had to rebuild its D3D device. No resource was refused; why the kernel refused
these draws was not examined (card filed from #6).

## Not covered

- A 3840x2160 target (the parked failure), other resolutions, more than one
  monitor, video playback, games, remote sessions, and a long session.
- One slot, one run of each configuration.
