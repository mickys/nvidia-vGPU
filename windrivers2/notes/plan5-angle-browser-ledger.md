# Plan 5 ANGLE and browser evidence ledger

This ledger separates API completion, framebuffer pixels, and desktop pixels. Historical receipts below are from G03; they do not qualify a matching G04 native run. The WoW64 deployment blocker is the absence of a matched signed dual-bitness installed package and x86 UMD/compiler receipt (see `tmp/qualification-queue/plan5-g04-01/HANDOFF.md`). No guest was touched in this follow-on.

| Milestone and adapter | Exact receipt | Result and limit |
| --- | --- | --- |
| Native EGL context, NVIDIA secondary | G03 `.344`, `10de:26b1`, ANGLE `2.1.26232` / `7b27cb135562`, EGL 1.5, GLES 3.0; `notes/g03-angle-window-20261119.md` | Explicit hardware device and window surface created on `DISPLAY2`; renderer and adapter checked. This is G03, not G04. |
| Native GLES framebuffer, NVIDIA secondary | Same G03 .344 run | Four interior RGBA pixels matched on both readback frames (8/8). The first two frames deliberately had no readback. |
| Native swap, NVIDIA secondary | Same G03 .344 run | Four `eglSwapBuffers` and `DwmFlush` calls succeeded. Successful calls alone do not establish visibility. |
| Displayed pixels, NVIDIA secondary | Same G03 .344 run, window (1584,204)–(1776,396) | GDI sampled owned desktop points on `DISPLAY2`: 4/4 on each of four changing frames; native exit 0. This is desktop observation, not physical sink capture. |
| Native EGL/GLES and swap, WARP | Same G03 .344 probe, `1414:008c`, two runs | Context and framebuffer checks passed (8/8 in each run); all eight WARP swaps and flushes returned success. |
| Displayed pixels, WARP | Same two G03 .344 WARP runs | Frame 2 stayed at frame 1 colors through the deadline: 0/4 in each run; frames 1, 3, 4 each 4/4. Exit 9 in both runs. Cause unproven. |
| Native primary adapter | `notes/g04-wgl-df30e2e-20261119.md` | WGL primary-display receipts are a different API and cannot qualify ANGLE EGL/GLES or its swap. No matching primary ANGLE receipt found. |
| Browser WebGL, NVIDIA | `notes/g03-browser-format-queries-20261119.md`, `notes/g03-brave-rgba8-20261119.md`, archived .344 Brave 1.100.58 startup | NVIDIA ANGLE D3D11 selected, but WebGL context creation failed after Viz invalid Skia backend format; compiler DLL Code Integrity 3033 rejection also logged. No browser pixels or present established. |
| Browser WebGL, WARP | Same archived .344 Brave startup | Sandboxed WARP passed 12 WebGL 2 readback samples. This is browser framebuffer evidence; it does not prove desktop visibility. |
| Earlier Chrome .328 | `notes/g03-sandboxed-chrome-20261118.md` | Default profile blocked WebGL 2. Explicit NVIDIA offscreen profile lost context and returned transparent black pixels after device removal; separate revision and workload. |

The .330 native RGBA8 control (`notes/g03-brave-rgba8-20261119.md`) found complete single-sample pbuffer FBOs on NVIDIA and WARP, but NVIDIA's GLES sample-count list was empty. That control has no window swap or desktop observation. The .344 Brave Viz failure's exact native operation remains unidentified. Do not equate native ANGLE success, WARP browser readback, or API success with visible browser pixels.

A fresh x64 ANGLE trial is independent of the WoW64 package. It requires an identified installed x64 graphics stack, exact adapter LUID and x64 UMD/compiler identity, matching x64 ANGLE DLL hashes, console session and display topology, then separate context, changing GLES readback, swap, window-owned desktop RGB, and browser WebGL receipts. The existing `src/um/osvgpu_angle_window_test.cpp` is the window probe. G02 owns the active guest; this handoff makes no guest claim.
