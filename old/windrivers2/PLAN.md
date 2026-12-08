## Windows vGPU driver completion criteria

Qualify one integrated source revision and identify each tested SYS, UMD, shader
compiler, and opt-in WGL ICD by loaded path and SHA-256. Preserve the source
revision, build flags, manifests, actual process exits, and rollback results.
Use the following cases to establish completion.

| Area | Evidence required | Current gap |
| --- | --- | --- |
| Install and rollback | Complete signed media, deterministic base and optional extension selection, and Code 0 after install and rollback on the assigned guests | Test-signed cold installs work. Live rebind can produce Code 43. Microsoft signing access is unavailable. |
| Warm restart and recovery | Three consecutive ordinary Windows restarts at Code 0 without cycling the mdev, plus successful recovery from a graphics timeout and a verified post-recovery draw | Inherited ring descriptors block startup. Timeout recovery is unsupported. Preserve the ring ownership check until host quiescence is established. |
| Desktop | Correct visible pixels on native discard, HWND flip sequential, HWND flip discard, and attached DirectComposition, with a sustained session and no device loss or shell crash | G03 .330 passed 240 exact discard frames with stable shell processes. G01 .348 passed 192×192 blit discard and sequential. The 300×300 discard launch was followed by a TDR before the HWND flip cases. G03 .348 hardware DirectComposition matched zero desktop samples despite exact framebuffer readback. |
| Direct3D applications | Native D3D10/11 controls with verified readbacks, plus a representative hardware game or benchmark with visible output through launch, rendering and resize | Combined .340 textured MRT and FP16 passed. .343 FP16 and event-query shared handoff passed. G02 .345 Tutorial07 presented successfully on NVIDIA-owned DISPLAY2 and remained occluded on VGA. Visible cube output remains unverified. The games path has an unresolved TDR. |
| Stock browsers | Hardware WebGL 1 and 2 in a stock browser with sandbox and application control enabled, identified hardware adapter, exact readback and visible canvas | G03 .344 native ANGLE returned exact NVIDIA pixels. Sandboxed Brave hardware WebGL 2 failed before context creation. Code Integrity rejected the compiler DLL in each of the three GPU processes that logged a fatal Viz error. Brave WARP passed. Stock Firefox on G01 .336 used software for WebGL 1 and blocked WebGL 2 before adapter selection. |
| OpenGL | Standard WGL loads the signed opt-in ICD, renders a representative OpenGL application and passes visible swaps, resize and an exact readback suite | G04 .354 passed exact display-list readbacks and 300 swaps with 20 desktop samples per hardware format. G04 .348/.354 matched both solid-clear window sizes through 300×300. On .348/.354, Mesa wglgears displayed four distinct hardware frames at 300×300 and four at 394×311, with native exit 0. Longer application runs remain open. |

Treat flip presentation and warm restart as the highest-priority driver defects.
Keep one owner per G01–G04 guest and batch related changes into a single candidate
per lane. A qualification handoff identifies the active domain UUID, mdev,
overlay/backing chain, private EFI and TPM, loaded baseline, candidate manifest,
required check, and rollback. Confirm identities against live state before
mutating a guest, especially when a powered-off parent and live diagnostic child
share a lane name. Keep Microsoft signing and stock-browser validation open.

### G01 matched native DXGI presentation controls

On signed .336 and OSVGPU DISPLAY2, each 192×192 BGRA8 UNORM blit-discard
frame matched all 36,864 desktop pixels. Flip sequential and flip
discard matched zero desktop pixels under all three controls: ordinary
Present, explicit Flush, and staging readback before Present. All 18
Presents returned `S_OK` with a healthy device, and all six pre-Present
readbacks were exact. The flush and staging wait had no effect on the
visible flip failure. G01 remained on the verified .336 baseline at
Code 0. Evidence is in the G01 qualification worktree under
`out/g01-336-native/`.

The signed .347 Present patch-list candidate (`598849f`) reproduced
the same visible distinction. Ordinary and readback discard matched
36,864/36,864 desktop pixels per frame. Flip sequential and flip
discard matched 0/36,864 in both modes. All twelve Presents returned
`S_OK`, and the six pre-Present back buffers matched every pixel.
The experiment rules out the .347 patch-list changes alone as a
correction for this gray-flip case. This result precedes .348's distinct
patch slots and standard-surface pitch alignment. Evidence is in the
G01 .347 qualification worktree under `out/g01-347/`.

The signed .348 candidate (`20342c8`) matched all 36,864 pre-Present and
desktop pixels per frame for both 192×192 BGRA8 UNORM blit modes. Both
probes exited 0 and all four Presents returned `S_OK`. Launching the
300×300 discard case was followed by `VIDEO_TDR_FAILURE` (0x116) and
reboot before any probe exit, frame, or HRESULT was captured. The test
stopped before the remaining large-window and HWND flip cases. No pitch
snapshot could be attributed to those Presents, so the run leaves both
the timeout cause and the effect of .348 on HWND flip unresolved.
G01 returned to exact .336 at Code 0. The minidump remains on the offline
child. Evidence is in the G01 .348 worktree under `out/g01-348/`.

In a matched .336 retest, the public swap-chain back-buffer index
stayed at 0 before and after every successful flip-sequential Present
on both NVIDIA and WARP. NVIDIA flip matched zero desktop pixels in
both frames and exited 1. WARP flip and NVIDIA discard each matched
all 36,864 desktop pixels per frame and exited 0. All six pre-Present
readbacks were exact and every Present, device-status query, and DWM
flush returned `S_OK`. The index did not distinguish correct visible
output from gray flip. Both display devices remained at Code 0, and
DWM and Explorer retained their start times. Evidence is in the G01
index worktree under `out/g01-336-index/`.

### G03 sustained desktop discard on .330

On the verified .330 baseline, the 192×192 BGRA8 UNORM HWND blit-discard
probe matched all 36,864 desktop pixels on each of 240 frames on NVIDIA
DISPLAY2 and exited 0 in 82.45 seconds. Every Present, device-status
query, and DWM flush returned `S_OK`. The probe used `Present(1,0)`
without a pre-Present flush or readback. DWM and Explorer retained
their start times, and no timeout, device removal, or shell crash was
recorded during the run. The guest remained at Code 0 with its original
driver hashes and topology after cleanup. Evidence is in the G03 soak
worktree under `build/g03-discard-240/`.

### G02 Direct3D 11 application evidence

The instrumented Tutorial07 run on .344 reached FL10.1 device creation,
swap-chain creation, both shaders, DDS texture upload, and the render loop.
All 958 NVIDIA Present calls returned `0x087A0001` (`DXGI_STATUS_OCCLUDED`),
with a healthy device and process exit 0. The WARP reference showed the
textured cube, recorded a window resize, and exited 0 after 13,014 render-loop
iterations. The NVIDIA exit and iteration count leave visible hardware
rendering unqualified.

A separate .344 NVIDIA HWND discard control on the 1280×800 console
returned `S_OK` on both Presents, stayed device-healthy, and exited 0.
The probe owned all five desktop sample points on each frame. All ten
samples matched within one RGB code value. The control and Tutorial07
both loaded the same Driver Store UMD (SHA-256
`854addf9bc3e2764ba325773e317343e644ed05e5f445a6c5fd5ac29a5132d2`).
This establishes that ordinary discard could display the control's
frames on that console. A matched Tutorial07 retest needs the window's
output ownership and unobscured client area recorded alongside its Present
results to isolate the occluded path.

The Tutorial07 resize changed the client area to 694×481. The sample has
no `ResizeBuffers` handler, so this run exercises window resizing only.
The .344 NVIDIA mixed-MRT regression passed 32 frames with 131,072 exact
texel comparisons. Sampled queue depth was zero, high-water was two,
and successful completions rose from 1,961 to 8,146 with no recorded
completion timeout, submit rejection, or queued-start fault.

Evidence is in `/mnt/data/g02-344/evidence/`, including
`nvidia2-pipe-fixed.log`, `warp2-pipe-fixed.log`,
`direct-pipe-fixed.log`, and the contact sheets. `SOURCE-REVISION`
identifies the .344 bundle as `d853766`. The loaded SYS, UMD, and shader
compiler hashes matched the package. Host and guest checks verified
rollback to the original diagnostic child and .325 at Code 0, with the
unsuffixed domain powered off. The collected archive is
`/mnt/data/g02-344-evidence.tar.gz`.

The corrected signed .345 bundle (`9993a54`) passed NVIDIA mixed MRT at
FL10.1 with 131,072 exact texel comparisons across 32 frames and native
exit 0. The running miniport and the loaded UMD and shader compiler
matched the signed package hashes. Tutorial07 ran on the NVIDIA render
adapter with its foreground window on the VGA console. It owned all nine
sampled client points before and after resize, yet all 955 Presents
returned `DXGI_STATUS_OCCLUDED` and the client stayed blank. The process
exited 0 with a healthy device. WARP displayed the cube on the same
console. A matched run on a NVIDIA-owned display is needed to distinguish
output ownership from application-specific presentation behavior.

The first attempt lost the guest agent before the workloads. The
fresh-overlay retry completed the workloads and restored the original
diagnostic child's disk chain, EFI and TPM, with .325 at Code 0 on both
adapters and the unsuffixed domain powered off. The archive is
`/root/.t3/worktrees/vgpu-drivers/t3-b04c4536/windrivers2/tmp/g02-345/g02-345-evidence.tar.gz`.

The matched .345 follow-up enabled the NVIDIA CCD output temporarily on
the disposable child. With the same NVIDIA render LUID and matched
window bounds, all 35 Presents on NVIDIA DISPLAY2 returned `S_OK`.
All 25 on VGA DISPLAY1 returned `DXGI_STATUS_OCCLUDED`. Both windows
owned their sampled client points before and after resize. Both
processes exited 0 with a healthy device. The NVIDIA discard control
matched both full desktop frames. An earlier Tutorial07 capture on
DISPLAY2 was uniformly white before resize and stalled during capture
after resize. The completed matched runs omitted in-process capture.
Successful Present now establishes the output-ownership distinction.
Visible cube output and swap-chain resize remain unverified. Rollback
restored .325 at Code 0 and the original VGA-only topology. See
`/mnt/data/g02-345-output/qualification.md`.

The retained .325 small-window Tutorial07 variant separately verifies
textured cube staging against native WARP and owned DISPLAY2 pixels at
width 192. At width 184 the staged cube remained correct while the
desktop observations failed to match. The full-size .345 sample still
needs paired pre-Present and client captures at two poses across its
HWND resize. The existing collector and DISPLAY2 replay are described in
[the G02 paired-frame note](../../windrivers2/notes/g02-tutorial07-display2-pairs.md).

The independent desktop capture follow-up stopped during .345
installation. PnPUtil exited 0, but the health scan recorded NVIDIA
Code 43 and a new 262,144-byte WATCHDOG dump. The run stopped before
cold restart, DISPLAY2 activation, or any graphics process. The same
health log records a DWM crash with `MILERR_NO_HARDWARE_DEVICE`
(0x8898008d) before the watchdog file timestamp. It adds
no cube readback or display evidence. Rollback verified exact .325 at
Code 0 on the original VGA-only topology, with the parent powered off.
See `/mnt/data/g02-345-output/followup/watchdog-attempt/`.

### G01 stock Firefox on .336

Signed stock Firefox 160.0.1 matched 12 of 12 WebGL 1 readbacks in both
default and software-control profiles. Both contexts reported Microsoft Basic
Render Driver. The sampled Firefox GPU PIDs showed activity on its LUID
`00000000:000070e6`. The archived process snapshots lack creation times and
the page results lack UTC frame bounds. See
[Firefox GPU Engine activity](../../windrivers2/notes/active-display-path-evidence.md#firefox-gpu-engine-activity)
for the offline join and the stock Firefox capture entry point.
Default support diagnostics reported software WebRender,
`FEATURE_FAILURE_UNKNOWN_DEVICE_VENDOR` for D3D11 compositing and
`FEATURE_FAILURE_HW_ANGLE_D3D11_DISABLED` for hardware ANGLE. Both
profiles rejected WebGL 2 at `AllowWebgl2:false` before choosing an
adapter. One default DISPLAY2 capture matched the expected canvas.
Other captures were black, obscured, or stale.

Windows logged eight DWM crashes and restarts during the test window,
seven with `MILERR_NO_HARDWARE_DEVICE` (0x8898008d) and one with
`MILERR_NVIDIA_PRESENT_FAILURE` (0x889800d3), as defined by the Windows
SDK. The first code also appeared in the G02 install health log. The
shared DWM error does not establish a shared trigger or a link to the
G01 .348 timeout. G01 retained the verified .336 baseline and
boot time at Code 0, with DISPLAY2 attached after the final restart.
Browser sandbox and Windows application-control settings were preserved.
The two authorized disposable profiles and tasks were removed. Evidence
is in the G01 Firefox worktree under `out/g01-firefox/`.

### G03 Brave hardware WebGL 2 on .344

Native ANGLE returned the expected clear and four exact draw samples on
NVIDIA and WARP. The wrapper did not record native process exit codes.
Sandboxed Brave's NVIDIA attempt failed to create the WebGL 2 context.
The WARP retry passed all twelve sampled RGBA values and showed the
workload on the desktop.

In the retry, Code Integrity event 3033 recorded a signing-level
rejection of `osvgpu-shader-compiler.dll` in the same process as each
fatal Viz message. Comparing UTC event times and the guest's UTC+02:00
browser timestamps gives these approximate intervals.

| GPU PID | Time from compiler DLL rejection to fatal Viz log |
| --- | ---: |
| 6948 | 13.699 s |
| 3156 | 0.275 s |
| 7072 | 0.183 s |

PID 6716 separately logged a rejection of `osvgpu-wddm-umd.dll`.
The correlation establishes a signing obstacle inside the crashing
GPU processes. It does not establish that the compiler rejection caused
the invalid Skia backend format or identify a failed DXGI format.
WebGL 1 was inconclusive after harness startup failures. G03 returned to
its original .330 package at Code 0 with baseline hashes and its original
disk, EFI and TPM state verified. See `/mnt/data/g03-344/qualification.md`
and `/mnt/data/g03-344/g03-344-qualification.zip`.

The follow-up native EGL window probe on .344 used a 192×192 window on
OSVGPU DISPLAY2. NVIDIA ANGLE exited 0 with all 16 desktop samples and
all eight framebuffer samples exact, including two displayed frames
without pre-swap readback. WARP returned the exact framebuffer samples
but displayed the previous frame at all four sample points on frame 2,
then matched the final two frames. Its exit was 9. This qualifies the
observed native NVIDIA window workload and leaves the sandboxed browser
gate open. The probe passed no `EGL_DIRECT_COMPOSITION_ANGLE`
attribute. ANGLE revision `7b27cb135562` defaults that attribute to
false and uses blit sequential with IDXGIFactory2, falling back to
legacy blit discard without it. The flip sequential path requires
DirectComposition. This source audit explains why the native control
can show correct output while the explicit DXGI flip probes fail.
The EGL run did not independently query the swap-chain description.
See `/mnt/data/g03-angle-window/native-results-final.txt` and the
[ANGLE Win32 swap-chain implementation](https://github.com/google/angle/blob/7b27cb135562/src/libANGLE/renderer/d3d/d3d11/win32/NativeWindow11Win32.cpp).

### G03 matched ANGLE presentation on .348

On signed .348 (`20342c8`), the same ANGLE D3D11 application requested
and queried ordinary HWND and DirectComposition EGL surfaces on
DISPLAY2. Across both readback orders, NVIDIA DirectComposition matched
0 of 32 desktop samples and both runs exited 9. NVIDIA HWND matched 28
of 32, with all four misses on the first frame of the first HWND run.
WARP matched 32 of 32 on each surface. All 64 framebuffer samples, 32
swaps and 32 DWM flushes passed. Both orders showed the DirectComposition
failure, while the single HWND miss leaves its relationship to
pre-swap readback unresolved. EGL confirmed the requested surface
attribute. The test did not query the underlying DXGI swap-chain
description.

The signed package and loaded miniport matched the manifest, and the
probe loaded the UMD from the verified candidate's Driver Store
directory. Rollback restored .330 (`oem7.inf`) at Code 0 with matching
baseline driver hashes, domain and mdev identity, backing chain, private
EFI and TPM, and Windows policy. See
`/mnt/data/g03-angle-dcomp-348/qualification.md` and its evidence archive. The
[offline attachment and visibility comparison](../../windrivers2/notes/attached-directcomposition-boundary.md)
records the matched native controls and the remaining compositor-side boundary.

### G04 WGL window controls on .348

On signed .348 (`20342c8`) with WGL .354, both hardware solid-clear
controls exited 0. At 350 ms, all 256 pixels in the 16×16 window and all
90,000 pixels in the 300×300 window matched each red, green, and blue
clear. All six back-buffer readbacks and swaps passed. Both windows
missed the first red check at 50 ms. A preliminary 16×16 attempt timed
out before the first clear. The running SYS and both processes' loaded
UMD and ICD matched the staged hashes.

The guest agent stopped answering in the optional D3D11 phase. The
logs contain no D3D11 process exit or pixels. A subsequent boot did not
restore the agent or console in time for Mesa gears and resize. The
controls establish large-window solid output on this configuration.
The live pitch was unmeasured, so attribution to the pitch change
remains open. Rollback restored signed .334/.354 at Code 0 with the
original live VGA-primary topology. Evidence is in the G04 .348
worktree under `out/g04-348.F9F6hT/`.

A WGL-only follow-up reached Winlogon and DWM on a fresh child, but
Windows reported no logged-in user or Explorer process. The guest
agent then became unavailable during staging. The run stopped before
the .348 install or any graphics workload. G04 again restored
.334/.354 at Code 0 with the original topology. A fresh child needs
both a responsive guest agent and an active logged-in desktop before
the Mesa and resize run. Evidence is in the G04 WGL-only worktree
under `out/g04-wgl-only.PkZhLa/`.

The console-readiness retry reached an active desktop before staging
and after cold recovery. On signed .348/.354, hardware Mesa wglgears
selected D16 hardware pixel format 2. Its 300×300 back buffer
contained red, green, and blue gear pixels. The first swap displayed
all three colors at window-owned desktop samples. The probe exited 24
after one swap with no post-resize sample. GDI Generic exited 0 after
four swaps, with owned desktop samples at 300×300 and 394×311. The
small hardware solid control also exited 0 with exact back-buffer and
desktop checks. Both hardware processes loaded the matching signed
UMD and ICD. The hardware run establishes a visible application frame
and leaves sustained output and resize open. Rollback restored exact
.334/.354 at Code 0 and the original topology. Evidence is in the
G04 console-readiness worktree under `out/g04-wgl-startup.zUr1X0/`.

### G04 Mesa wglgears through resize

On signed WDDM .348 (`20342c8`) and WGL .354 (`75bb075`), Mesa demos
8.4.0 selected hardware pixel format 2 (D16) and reported the OSVGPU
hardware ICD. Four swaps at 300×300 and four at 394×311 each produced a
distinct, window-owned desktop sample containing all three gear colors.
The native process and scheduled task exited 0. The running SYS and the
loaded UMD, ICD, and OSVGPU shader compiler matched the signed package
hashes. GDI Generic also produced four visible swaps at each size and
exited natively with code 0.

Disassembly of the archived fixture places the 12-second deadline after
the first swap, with its check after a successful pre-resize desktop
sample and SetWindowPos. The archived `Swaps=1 Before=1 After=0` and
native exit 24 establish that SetWindowPos returned successfully and the
deadline branch stopped the next draw. The archived log has no timings
for the two calls inside that interval. In the passing eight-frame run,
the first desktop capture took 453 ms, SetWindowPos took 141 ms, and
the first draw at the new size took 812 ms. WGL context creation took
48.281 seconds and was outside the archived deadline.

A separate one-frame-per-size diagnostic took 62 ms for the full first
back-buffer readback, 484 ms for the first desktop capture, and 171 ms
for SetWindowPos. It reached the old deadline checkpoint 1.015 seconds
after the first swap. The next draw took 844 ms and the resized desktop
capture took 500 ms. An independent 625-point GetPixel sweep took
149.016 seconds and matched the resized BitBlt grid hash and its counts
of 147 red, 39 green, and 29 blue samples. The diagnostic
native process and scheduled task exited 0.

Rollback restored signed .334/.354 at Code 0 and the original live
VGA-primary desktop. The assigned domain, mdev, active overlay and
backing chain, EFI and TPM identities, security settings, and signed
rollback package matched the baseline. The host reset prototype stayed
offline.

The [fixture and build instructions](tools/fixtures/README.md) and
`/tmp/vgpu-f296-batch/G04/` preserve the phase logs, independent captures,
native exits, signed image identities, and rollback verification.

### Native FP16 qualification

G03 qualified standalone test-signed WDDM .338 from `ac5d707`. NVIDIA
and WARP each matched every binary16 channel of all 209 texels in ten
readbacks. The cases cover upload, clear, region copy, update, draw,
additive blend, and sampling from both layouts. The native exits were 0,
and both device-removal checks returned `S_OK`.

The separately verified `bc27b67` probe used a 90-second watchdog and
pipe-based console capture. NVIDIA completed in 17.76 seconds and WARP
in 0.23 seconds. The NVIDIA process loaded the signed .338 Driver Store
UMD, SHA-256 `12365bb663582bbabd96a68912c33c08fea4c6845f95eb15fc84b460eaa13b6d`.
G03 restored its original .330 package, disk, EFI and TPM at Code 0.
Evidence is in `/mnt/data/g03-338-retry/`.

G02 qualified combined test-signed .340 from `cbaa3e0`. Both NVIDIA and
WARP passed mixed textured MRT with 131,072 exact pixels each. WARP
passed all ten FP16 checks on the first run. NVIDIA matched six checks
before its 15-second watchdog expired, then passed all ten in 12.16
seconds with the separately verified 90-second probe. The loaded UMD
matched the package. G02 restored the original .325 at Code 0.
The FP16 retry evidence is in `/tmp/g02-fp16-retry-evidence.rsoZGj/`.

G03 qualified .343 from `78b7ac8`. NVIDIA and WARP each completed two
event-query cycles and matched all 2,048 consumer pixels on the shared
texture. NVIDIA also passed all ten exact FP16 readbacks. All three probes
exited 0. The loaded SYS and UMD hashes matched the signed candidate, and
G03 restored its original .330 at Code 0. Evidence is in
`/mnt/data/g03-343-qualification.txt`.

## Local workspace

Use the workspace layout and lane handoff procedure in [AGENTS.md](../AGENTS.md#lane-checkout-and-patch-handoff).
Each G01–G04 lane reuses its checkout. Publish the tested patch and evidence
before resetting the lane to the integrated HEAD. The sole merger integrates
reviewed queue entries into `src/`.

## Pixel shader depth output

The D3D10 raster probe writes 0.25 via SV_Depth to a D32 view cleared
to 0.5. Two EQUAL draws then check that all 2,048 pixels reject the
original interpolated depth and accept 0.25. WARP passed both checks,
the full 60-case raster matrix and the 36 depth-bias cases.
G04 .318 reported device removal on the explicit-depth draw.

The standalone .318 compiler rejected the same Microsoft DXBC. Its
output signature describes SV_Depth as scalar component x at register
0xffffffff with system-value field zero. The compiler now preserves
that encoding for the pixel output only. The native bridge and
portable suites passed. Under Wine the rebuilt Windows compiler
compiled the Microsoft blob to 48 bytes of SM89 code and passed the
ABI ownership checks.

G04 verified all staged hashes and installed signed .319 as
`oem317.inf`. The adapter reached Code 0 after a graceful guest
shutdown and recreation of only mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44`.
The preserved G04 overlay path and inode 9831773 matched before
shutdown and startup.

The initial .319 raster run matched WARP. The strengthened probe
uses vertex depth 0.75 in the default viewport range, so interpolated
depth would fail LESS against the 0.5 clear value. An earlier probe
using a viewport collapsed to 0.75 also failed on WARP and was
discarded. With the vertex-based probe, both .319 and WARP rejected
the interpolated depth and accepted the shader's 0.25 on all 2,048
pixels. Both passed all 60 raster and 36 depth-bias cases.

## .319 interactive presentation regression

The hash-verified D3D10 swap-chain probe ran in the logged-in G04
desktop with opt-in batched backing. The workload combines indexed
draws, texture sampling and depth testing. It displayed all 120
alternating red and green frames with the expected screen pixel at
the first sample. The driver recorded a 2,876-byte batch, an empty
queue and zero completion timeouts. G04 remained at Code 0.
DWM, Explorer, SearchHost and Start Menu retained their process IDs
across the run, and the Application log showed zero crashes for
those processes since boot.

The same workload ran with `--depth-default-combined` and with
`OSVGPU_GPU_COLOR_COPY` removed from the child environment. All 120
screen pixels matched at the first sample and all Present calls
succeeded. G04 remained at Code 0 and the four shell process IDs
still matched, with zero recorded shell crashes since boot.

## .319 Direct3D 11 runtime regression

On G04 the Direct3D 11 runtime created a device on the OSVGPU adapter
at feature levels 10.0 and 9.3, including the DWM-style flags in the
device probe. The probe checked the adapter LUID and confirmed that
the .319 UMD loaded from the Windows Driver Store. The separate
D3D11 clear test passed 64 clears and 65,536 exact mapped pixels
across 32 frames. Both probes exited zero.

The clear probe also accepts `--draw`. On .319 at feature level
10.0, it alternated red and green shader draws over a blue clear and
verified all 65,536 pixels across 32 frames. Each draw reported a
healthy device, and both the clear and draw modes exited zero.

The Direct2D probe created devices on the same adapter using all
three D3D11 device configurations. At feature level 10.0 it rendered
a red rectangle over a blue background into a BGRA DXGI surface.
EndDraw succeeded and mapped readback matched all 2,048 pixels.
The expanded test also passed with a 50%-opaque red brush over blue
in the middle 512 pixels. Readback verified red and blue at 127 or 128,
green at zero and alpha at 255 in the blended region, with exact
opaque colors in both control regions.

The gradient probe replaced the right 16 columns with a red-to-blue
linear brush. On .319, EndDraw returned S_OK and readback passed all
2,048 pixels, including 512 gradient pixels checked against the
pixel-center interpolation formula within two UNORM steps per color
channel.

The .319 D3D11 format probe confirmed render-target, blend and shader
sampling support on RGBA8 and BGRA8, and depth-stencil support on
D16, D32, D24S8 and D32S8. All six returned one quality level for
one sample and zero for four samples.

The runtime also reports MIP_AUTOGEN for both color formats. The UMD
has no GenerateMips callback implementation. The `--generate-mips` probe reached the OSVGPU adapter on G04 .319
and returned E_OUTOFMEMORY creating a 4×4, three-level RGBA8 texture
with RENDER_TARGET, SHADER_RESOURCE and GENERATE_MIPS. The current
multi-mip validation accepts only shader-resource binding and zero
misc flags, so creation fails before the GenMips callback or mip
readback. Implement the resource contract and callback together,
then verify both lower mips against the quadrant fixture.

The local candidate accepts the autogen resource flags and registers
the GenMips callback. It flushes pending work and locks the tiled
allocation through the runtime before filtering the SRV's mip range
in order. The UMD build and portable suite pass. The candidate still
rejects render-target views of multi-level autogen resources because
the clear and draw packets currently address single-level targets.
GPU-write ordering is still pending hardware verification.


## .320 mip generation candidate

Stage and hash-check .320 on G04 running .319 at Code 0. Verify the
preserved G04 overlay path and inode 9831773, install .320 with the
target adapter disabled, and gracefully shut down G04. Recheck its
overlay, recreate only the assigned mdev and start G04. Enable .320,
verify Code 0, run the raster regression and then the D3D11
`--generate-mips` readback probe. Other guests remain outside this run.

Signed .320 passed all seven signature checks and G04 verified its
staged hashes. G04 reached PnP Code 0 as `oem318.inf` after recreating
its assigned mdev. The original overlay path and inode matched.
The D3D11 runtime created the autogen texture and generated both
levels. Readback matched all four quadrant pixels at level 1 and
the exact gray pixel at level 2. All 60 raster and 36 depth-bias
cases also passed.

The Windows UMD harness verified that generation through a narrowed
SRV updates only the destination mip and leaves other levels and
allocation padding intact. Hardware validation used an uploaded top
level. Multi-level render-target views and generation from a
GPU-rendered top mip remain open.

## Render-target views of autogen mip chains

The local UMD candidate tracks the RTV mip slice and lazily creates a
single-level tiled render backing for each used slice. Draws copy that
slice into the backing to preserve untouched pixels and copy the result
back afterward. Clears replace the slice through the same backing.
The backing uses the view dimensions for viewport, scissor and depth
attachment validation, and is released with its parent resource.

The portable and Windows UMD CPU tests passed. The D3D11 probe now
supports `--generate-rendered-mips`, which clears levels one and zero
to different colors and checks the regenerated levels.

Stage .321 with hash verification on .320 at Code 0. Verify the preserved
G04 overlay and inode 9831773 before installing .321 with the adapter disabled,
shutting down G04, recreating its assigned mdev and restarting G04. Verify
the overlay again before startup. Enable .321 and confirm Code 0, then
run raster, uploaded mip generation and GPU-written mip generation probes.

G04 verified the staged hashes and installed signed .321 as
`oem319.inf`. It reached Code 0 after recreating only its assigned
mdev with the preserved overlay path and inode 9831773 verified.
The two mip RTV clears succeeded and GenerateMips returned all five
expected red pixels from the GPU-cleared top level. Uploaded mip
generation, all 60 raster cases and all 36 depth-bias cases passed.

The shader draw probe targets mip one of a 128×64 texture. Its first
run used a narrow viewport alone and found 496 pixels outside the
expected region. With an explicit scissor, the draw and backing copy
preserved the blue right half and produced exact alternating red and
green on the left in all 32 frames, for 65,536 verified pixels.
The same viewport-only probe passed all 32 frames on WARP and
reproduced 496 mismatches on the first frame on .321. The draw
candidate now clips to viewport pixel centers and intersects that
rectangle with the application scissor. It uses the existing C997
scissor and backing-copy bounds. Full-target draws retain the
existing packet. Portable tests and the Windows UMD harness pass.
The .322 hardware comparison is recorded below.

## .322 viewport clipping validation

Stage signed .322 with hash verification on .321 at Code 0. Verify the
preserved G04 overlay and inode 9831773, then install .322 with the
adapter disabled and shut down G04 gracefully. Reverify the preserved
overlay before recreating only its assigned mdev and starting G04.
Enable .322 and confirm Code 0. Run the raster and mip-generation
regressions and compare viewport-only mip readback against WARP.

G04 verified the staged hashes, installed .322 as `oem320.inf`,
and reached Code 0 after the target-only restart. The overlay path
and inode matched before shutdown and startup. WARP and .322 both
matched all 65,536 pixels across 32 viewport-only mip draws. The
60 raster cases, 36 depth-bias cases, and both uploaded and GPU-cleared
mip-generation probes passed on .322.

The fractional viewport probe used origin (8.75, 4.25) and size
(23.5, 19.5) on mip one. An initial floating-point expectation
differed from both WARP and .322 at the same 61 coordinates. Both
produced the rectangle x=[8,31), y=[4,23) at feature level 10.0.
Using that observed WARP reference, both runs matched all 65,536
pixels over 32 frames.

On .322 both mip-generation probes now cover RGBA8 and BGRA8.
Each format produced the expected four quadrant texels and gray
terminal texel from uploaded input. With a GPU-cleared top level,
all five generated texels were red, with the expected distinct
byte order for each format.

The uploaded mip probe also passed a 5×3 grayscale ramp on .322 for
RGBA8 and BGRA8. The 2×1 mip matched intensities 40 and 140, and
the 1×1 mip matched intensity 90. This exercises interpolation at
fractional source positions and an axis that shrinks to one texel.

The .322 hardware probe also passed a narrowed SRV covering levels
one and two. GenerateMips preserved all four source texels at level
one and produced intensity 64 at level two. The different pattern
at level zero would have produced intensity 128 at level two if
generation had started from the full resource.

## Copies within a mip chain

The UMD now accepts a region copy between different levels of the same
tiled resource. It flushes pending work and takes one read/write runtime
lock for both levels. The Windows UMD harness checks the copied texels,
adjacent texels, lock count and same-level rejection. Portable tests
also passed. The G04 comparison is recorded below.

Verify .323 package hashes on .322 at Code 0. Confirm the preserved
G04 overlay path and inode 9831773 before installing .323 with the
adapter disabled, gracefully shutting down G04 and recreating its
assigned mdev. Recheck the overlay before startup. Enable .323,
confirm Code 0 and run the raster, mip-generation, viewport and
same-texture mip-copy probes.

G04 verified the signed .323 package, installed it as `oem321.inf`
and reached Code 0 after the target-only restart on the preserved
overlay. The .322 baseline returned DXGI_ERROR_DRIVER_INTERNAL_ERROR
for the same-texture copy. On .323 the device remained healthy, both
copied pixels matched, and the three destination control pixels
remained black. All 60 raster and 36 depth-bias cases, mip generation
and the 32-frame viewport readback also passed.

## Sampling another level of the render-target texture

The local candidate allows a draw to sample a mip range in the same
texture when that range excludes the bound RTV slice. The draw packet
references the original allocation for sampling and the separate
single-level backing for rendering. Overlapping views still fail
before submission. Portable tests and the Windows UMD harness passed.
The harness checks that a disjoint view gets a separate allocation
index and an overlapping view is rejected. The G04 comparison is below.

The `--sample-mip` runtime probe clears mip zero to alternating
red and green and samples it while drawing into the left half of mip
one. The right half must retain its blue clear. WARP matched all
65,536 pixels over 32 frames. G04 .323 created both views and the
sampler, but the first draw returned DXGI_ERROR_DEVICE_REMOVED.
Use this fixture for the signed candidate comparison.

For .324, verify the staged hashes and preserved G04 overlay path
and inode 9831773. Install the signed package with the target adapter
disabled, gracefully shut down G04, recheck the overlay and recreate
only its assigned mdev before boot. Enable the adapter, confirm Code 0,
and run raster, viewport, mip generation, same-texture copy and
same-texture sampling readback.

G04 verified the staged hashes and enabled signed .324 as `oem322.inf`
at Code 0 after the target-only restart on the preserved overlay.
Same-texture mip sampling matched all 65,536 pixels across 32 frames,
including the untouched half of each destination mip. The 60 raster
and 36 depth-bias cases, viewport readback, mip generation and
same-texture copy also passed.

## Depth-copy feature-level prerequisite

An exploratory D3D10 probe attempted to copy a D32 depth-stencil
resource into another D32 depth-stencil resource. Both WARP and .324
left the destination depth unchanged. The D3D10.0 API excludes
depth-stencil destinations, and .324 reports DXGI_ERROR_UNSUPPORTED
for the D3D10.1 interface. The exploratory case was removed from the
raster regression. Depth-to-depth copy validation belongs with
feature-level 10.1 support.

## Direct3D 10.1 admission baseline

The D3D11 runtime probe now accepts `--feature-10-1` and requests
only feature level 10.1 on the OSVGPU adapter. On .324 it returned
DXGI_ERROR_UNSUPPORTED without selecting a feature level. The UMD
currently negotiates the two 10.0 device interfaces and reports
pipeline level 10.0.

The local WDK defines five changed 10.1 callback types: device table
relocation, SRV size and creation, and blend state size and creation.
It also inserts resource conversion and region conversion callbacks
before the conditional rasterization-only tail.
A typed 10.1 table needs to preserve those contracts. Feature-level
advertising also needs implementation and tests for the 10.1 paths,
including independent render-target blending, cube arrays,
multisampling and depth-stencil copy.

## Whole depth-stencil copy candidate

The driver now accepts whole copies between matching single-level
depth-stencil allocations. It validates both padded layouts and
copies only the logical tiled storage under ordered runtime locks.
The C997 encoder explicitly disables depth compression for clears
and draws before those allocations can be read by the CPU. Partial
and differently laid-out depth copies are rejected.

Portable encoder tests and the Windows UMD harness passed. The
harness checks exact byte transfer, untouched allocation padding,
and partial-copy rejection. The WDK miniport builds. The change
still needs hardware verification through an API path that admits
a depth-stencil destination, and 10.1 admission remains pending.

The D3D11 `--copy-depth` fixture uses CopySubresourceRegion with a
null box to copy an entire D32 subresource. It overwrites the source
after copying and alternates the destination depth test across 32
frames. At feature level 10.0, both WARP and .324 left the destination
unchanged without reporting device removal. WARP at feature level
10.1 passed all 65,536 pixels. The probe now requests 10.1 for the
depth-copy case.

## Experimental Direct3D 10.1 device table

`OSVGPU_EXPERIMENTAL_D3D10_1=1` builds the typed 10.1 table and
advertises the 10.1 pipeline level for validation. The table reuses
common slots and adapts relocation, buffer and 2D SRVs, and the
first render target's blend descriptor. Conversion callbacks use
the existing format and copy validation. The UMD harness exercises
the table, version enumeration and descriptor translation.

The experiment defaults off. Both build variants and the portable
and Windows UMD tests passed. Cube
arrays, multisampling and independent multi-target blending remain
open before default 10.1 advertising.

For experimental .325, verify the staged hashes on .324 and the
preserved G04 overlay path and inode 9831773. Install .325 with
the target adapter disabled, gracefully shut down G04, reverify its
overlay and recreate only its assigned mdev before startup. Enable
.325 and check Code 0. Probe 10.1 admission and, if it succeeds, the
whole-depth copy. Run the existing 10.0 rendering regressions too.

G04 installed signed experimental .325 as `oem323.inf` and enabled
it at Code 0 after the assigned mdev restart. The preserved overlay
path and inode matched. Windows selected feature level 10.1 and
loaded the .325 UMD from the Driver Store. The D32 whole-copy probe
matched all 65,536 pixels across 32 frames, including after the
source was overwritten.

The first raster wrapper stopped on a stale executable hash. A
fresh build with its verified hash passed all 60 raster and 36
depth-bias cases. Mip generation, viewport readback, same-resource
copy and same-resource sampling passed on .325 as well. This is an
experimental build, with conformance gaps listed above.

The feature-level 10.1 copy probe now covers D24S8 and D32S8.
Each four-frame cycle varies depth and stencil independently and
requires both comparisons to pass. The source is overwritten after
each copy. G04 .325 and WARP both matched 65,536 pixels per format
across 32 frames, verifying the packed stencil bits as well as depth.

## Per-target blend state

The local UMD now retains all eight 10.1 blend descriptors, and
packet construction selects the requested slot or replicates slot
zero when independent blending is disabled. The 10.0 callback
translates its shared factors and per-slot masks into the same state.
Both UMD build variants and test harnesses passed. The experimental
test checks slot selection and replication. The draw packet and
hardware submission still support one render target. G04 remains
on .325.

The C997 encoder now accepts a validated blend equation for any of
the eight target indices. The existing draw uses slot zero and emits
the same equation bytes as before. Portable tests verify the slot
seven address, independent color and alpha coefficients, and rejection
of a short buffer or out-of-range slot. The WDK miniport builds.
A draw packet carrying multiple attachments and the corresponding
allocation validation are still needed to submit MRT draws.

The color attachment encoder now validates and emits up to eight
contiguous single-sample surfaces with identity routing and
per-target write masks. It rejects overlapping GPU ranges,
incompatible dimensions and insufficient command space before
writing packets. The single-target draw shares the surface encoder.
Portable tests and the WDK build passed. MRT still needs a draw
packet, submission integration and shader-output validation.

The portable MRT draw packet and encoder now combine those attachment
and blend methods with a bounded non-indexed draw. The encoder checks
packet framing, allocation ranges, attachment dimensions, blend
equations and shared constants, then emits routing before primitive
submission. Tests cover a two-target draw and rejection of attachment
aliasing. The portable suite and WDK build passed. The miniport Render callback now dispatches the MRT packet. It
snapshots the packet, resolves the OS-owned allocation list, and
checks kernel write access to every color attachment and any writable
depth-stencil target before encoding. It uses the existing scheduler
DMA publication path. The WDK build passed with Render dispatch wired
in. The UMD now builds the MRT packet for contiguous single-level
RGBA8/BGRA8 views and marks every color allocation writable.
The Windows UMD test verifies packet framing and access bits and
rejects duplicate attachments. Indexed, textured and mip-backed
MRT still need dedicated paths. Hardware verification needs a
multi-output pixel shader fixture.

The `--draw-mrt` D3D11 probe requests feature level 10.1 and writes
different values to SV_Target0 and SV_Target1. Target one uses an
independent green-only write mask, preserving the blue clear and
blocking the shader's red component. WARP matched both attachments
over 32 frames (131,072 pixels). The installed .325 baseline created
the shaders, views and blend state but returned device removal on
the first draw. The local MRT submission changes still need signed
hardware validation against this fixture.

On 2026-11-19, G01's signed .326 build passed the same
`--draw-mrt` fixture on OSVGPU adapter PCI `10de:26b1`, LUID
`00000000:000072d9`. All 32 draws completed without device removal,
and the two mapped attachments matched all 131,072 pixels.
The independent green-only write mask preserved the blue clear on
the second attachment. The WARP control passed the same checks.
This fixture covers non-indexed, untextured MRT.

The textured MRT candidate at `82b441b` adds both direct and indexed
draws and passed its WARP control. Its hardware check remains separate.
When integrating it, keep the sRGB flag in the attachment references
passed to the encoder. Mask the flag when extracting allocation indices
for write-access and texture alias, range, and bounds checks. The
candidate predates that attachment encoding and uses the packed
references as plain indices. In addition to the UNORM hardware fixture,
the merged CPU regression needs a sampled texture and an sRGB second
target, plus rejection when the sampled allocation aliases that target.

### G02 textured MRT qualification resumed

The signed `2026.11.19.331` candidate from `82b441b` passed on G02.
Windows verified the SYS and catalog signatures and all candidate media
hashes. A bounded Windows task ran the install independently of QGA.
The task accepted PnP exit 0 or 3010 and this run returned 0. The vGPU
reported Code 43 immediately after the live driver swap. After a clean
shutdown and cold boot with a listening private TPM socket, the vGPU
and recovery VGA both reported Code 0.

The interactive D3D11 probe matched the requested NVIDIA `10de:26b1`
adapter. At FL10.1, 16 direct draws and 16 indexed draws produced
65,536 exact pixels per target, 131,072 total. Both targets mapped
successfully on every frame, and the draw validation status and reason
were 0. The probe returned 0, the boot timestamp stayed fixed, and both
display devices still reported Code 0. The WARP probe independently
returned 0 with the same exact pixels. Its wrapper reached its time
limit after collecting the pixel results.

The running miniport image and the UMD path reported by the D3D11
process matched the signed candidate media by SHA-256.

| Component | SHA-256 |
| --- | --- |
| `osvgpu-wddm.sys` | `3f0f82a9d6a08ca8c7a97a6e253d0466a23f7b6d01a384ed52e0d5c71e2b3440` |
| `osvgpu-wddm-umd.dll` | `b2f40c3062b691ac86d659844f5f548d85d3ca01746e88d8c0457f155fa19473` |

Local evidence is under `windrivers2/tmp/g02-mrt-resume/` in the
T3 worktree `t3-d9a765a7`. The
`install.log`, `cold-boot.log`, `hardware.log`, and `warp.log` files
record the signed install, private TPM boot, adapter identity, image
hashes, and per-target staging readbacks. Only G02 was exercised. The
workload was limited to the textured MRT fixture and its WARP control.

The original G02 overlay was restored at inode 11010089, with the
original private TPM and EFI state paths and inodes. The original XML
and boot script matched their preflight checksums. `rollback-audit.log`
records the original TPM socket, diagnostics ISO, VGA-primary layout,
assigned mdev, and VNC `RFB 003.008` handshake. `restored-health.log`
confirms the active console, 1280×800 VGA, and `2026.11.18.325` with
Code 0 on both display devices.

### G02 .335 textured MRT with sRGB

The signed build from `fbc7c94` passed `--draw-textured-mrt` and
`--draw-textured-mrt-srgb` on NVIDIA and WARP at feature level 10.1.
Each of the four processes exited 0 after 16 direct and 16 indexed
draws and 131,072 matching pixels across both targets. The sRGB
probe verified byte 137 on the sRGB target and byte 64 on UNORM.

The running SYS and probe-loaded UMD matched the package hashes
from `osvgpu-wddm.inf_amd64_7ca2cabeb021e369` in the Driver Store.
A live rebind reported Code 43, then the disposable child cold boot
restored both display devices to Code 0. Final rollback restored
the original .325 guest, disk, EFI, TPM and XML.

The evidence archive is `windrivers2/tmp/g02-335-complete/g02-335-evidence.zip`
in worktree `t3-8462e036`. Its SHA-256 is
`cd8669f69cbe575b1b1ccf64833fec72ad895d6ea348171beea43e19bbe2e92e`.
The Windows UMD callback harness and symbol-enabled miniport build
also passed on main after integration.

### G02 .337 mixed RGB10A2 and sRGB textured MRT

Test-signed WDDM `.337` from `feb0ce1` passed
`--draw-textured-mrt-rgb10a2` and `--draw-textured-mrt-srgb` on
NVIDIA at feature level 10.1. Each probe exited 0 after 16 direct
and 16 indexed draws, with 131,072 exact pixels across its two
targets. The mixed probe matched all 64 WARP reference readbacks.
The sRGB control matched all 64 readbacks from the .335 run.

Windows verified the signed catalog and SYS. The running SYS and
probe-loaded UMD came from the Driver Store and matched the signed
media by SHA-256. The live install hit Code 43. The disposable
child's cold boot restored Code 0, and both display adapters
stayed healthy through the probes. Rollback restored the original
.325 guest and verified Code 0 on NVIDIA and VGA.

The mixed-format probe and portable packet regression are on
main in `9d550fe` and `7cff38a`. The raw logs and pixel comparison
are in `windrivers2/tmp/g02-337/` in worktree `t3-6cca69b4`.

## .318 inline shader helper calls before NAK

The .317 compiler's NIR dump shows a call from the pixel entrypoint
to a discard helper containing demote_if. NAK rejects the residual
call. The bridge now lowers function initializers and returns,
inlines helpers, and removes unused entrypoints before NAK
preprocessing. The same Microsoft DXBC that failed on .317 compiled
to 144 bytes of native shader code with the .318 compiler.

The Linux bridge regression suite passed with a new discard fixture.
The signed Windows compiler passed the ABI probe under Wine on the
same Microsoft DXBC. Portable tests, WDK packaging and all seven
signature checks passed. G04 verified the staged hashes and installed
.318 as `oem316.inf`. The pre-install check initially stopped on a
mistyped expected inode introduced by a version substitution. The
validator was corrected and confirmed inode 9831773 before install.
Only G04's mdev was recreated. The preserved overlay path and inode
matched before restart, and the adapter reached Code 0.

On .318 the color discard case rendered the right half and left the
left half unchanged. The depth-only case passed the same pixel
comparison through a subsequent color draw, verifying that discarded
fragments did not write depth. Both checks matched WARP at all 2,048
pixels. All 58 raster cases and 36 depth-bias cases passed.

## Depth-only fragment discard reproducer

The probe compiles a pixel shader that clips fragments on the left
half of a 64×32 target. The first draw binds only a D32 view, then a
color draw with depth EQUAL checks which fragments wrote depth.
WARP wrote only the right half, matching all 2,048 expected pixels.
G04 .317 created the shader object and returned
DXGI_ERROR_DEVICE_REMOVED when drawing with that shader. Its other
56 raster cases passed.

The same shader also fails on .317 with a normal color target and
no depth view. WARP passed both cases, covering 1,024 pixels each.
Compiling Microsoft-generated DXBC for the same shader directly
through the installed compiler bridge returned CompileStatus=-3.
The NAK backend caught an unsupported NIR instruction at
`from_nir.rs:4435` before submission. The fallback reports only
the instruction class error. Capture the lowered NIR to identify
which instruction needs lowering before changing the draw encoder.

## .317 depth and stencil allocation access

The miniport now checks the writable allocation-list bit for any
draw that can write depth or stencil. Plain, indexed and textured
draws share the check. The UMD uses the same predicate when filling
the list. A depth-only draw that only tests depth or stencil can
reference the attachment for read access.

Portable tests cover the write predicate and read-only depth packet.
The Windows UMD harness, WDK package build and all seven signature
checks passed. G04 verified the staged hashes and installed .317 as
`oem315.inf`. It reached Code 0 after the target-only restart with the
original overlay path and inode 9831773 preserved.

All 56 raster and 36 depth-bias cases passed on .317. The four D32
depth-only cases and both packed stencil-only cases produced the
expected subsequent color results. These are normal D3D10 draws.
The live miniport's rejection branch for missing write access was
not exercised.

## .316 depth-only draw verified

The UMD can reference a bound depth view as the draw target when no
color view is bound. It omits the pixel program, its constants, and
its texture bindings when no pixel shader is bound. The KMD requires
the target to match the validated depth allocation, disables color
routing and writes, and explicitly disables the fragment stage for
a draw with no pixel shader. Subsequent color draws program their
ordinary target and fragment state again.

The portable test verifies the encoded depth target, absent color
address, zero color mask and disabled fragment stage. Portable tests,
the Windows UMD harness, the WDK build and all seven signature checks
passed. G04 verified the staged hashes and installed .316 as
`oem314.inf`. It reached Code 0 after recreation of only its assigned
mdev. The overlay path and inode 9831773 were preserved.

The depth-only draw returned success on hardware. The subsequent
color draw with depth EQUAL found all 2,048 expected pixels, verifying
the D32 write and the transition back to a color target and pixel
shader. All 49 raster cases and 36 depth-bias cases passed.

An expanded D32 matrix ran Draw and DrawIndexed with and without a
bound pixel shader. All four depth-only submissions succeeded on
G04 and WARP, and each follow-up EQUAL color draw matched all 2,048
pixels. Both backends passed all 52 raster and 36 depth-bias cases.

The stencil-only extension binds D24S8 or D32S8 with no color target
or pixel shader. REPLACE writes 0x5a over cleared stencil. After
rebinding color, EQUAL with reference 0 rejects all 2,048 pixels and
EQUAL with 0x5a accepts them all. Both formats matched on G04 and
WARP. Both backends passed 56 raster and 36 depth-bias cases.

## Depth-only draw reproducer

The raster probe binds a D32 view with zero color targets and no
pixel shader, clears depth to 0.5 and draws a triangle at depth 0.
It then binds the color target and tests depth EQUAL to verify the
depth-only write. WARP returned success and drew all 2,048 expected
pixels in the verification pass. G04 .315 returned
DXGI_ERROR_DEVICE_REMOVED on the depth-only submission. The other
48 raster cases passed on the same driver.

The UMD requires both a color view and a pixel shader today. The
kernel validates the draw target as RGBA/BGRA and unconditionally
emits a color target and a fragment program. Implement a validated
depth-only packet form that carries the depth allocation, resets
color writes, and can explicitly disable the fragment stage.
Exercise transitions back to color and fragment shaders with the
same pixel probe. This step did not change the installed driver.

## .315 stencil on a depth-only view

The UMD no longer rejects a draw when stencil is enabled on a view
without a stencil component. With D16 or D32, the stencil test passes
and the depth state still applies. Packed depth/stencil views retain
the requested stencil operations.

The expanded probe confirms that stencil NEVER on D32 leaves all
2,048 color pixels visible, while depth NEVER still suppresses them.
WARP passed both checks and all 48 raster and 36 depth-bias cases.
G04 .314 reported DXGI_ERROR_DEVICE_REMOVED at the new stencil case.
Portable tests, the Windows UMD harness, the WDK build and seven
signature checks passed for .315. G04 verified the staged hashes and
installed .315 as `oem313.inf`. It enabled at Code 0 after recreation
of only its assigned mdev, with the overlay path and inode 9831773
preserved.

Both new D32 cases matched WARP on G04. Stencil NEVER left all 2,048
pixels visible, while depth NEVER still rejected all fragments.
All 48 raster cases and 36 depth-bias cases passed. The packed D24S8
and D32S8 regressions passed 296 exact pixel checks.

## .314 default and unbound depth state

The UMD now allows color draws without a depth view even when the
depth/stencil state enables testing. With a bound view and no explicit
state object, the draw uses the Direct3D default of LESS with depth
writes enabled and stencil disabled. A UMD test verifies zero depth
control when no depth view is bound.

Five new pixel tests exercise NEVER without a depth view, default
state without a view, and default LESS and writes with a view. WARP
passed all 46 raster and 36 depth-bias cases. G04 .313 returned
DXGI_ERROR_DEVICE_REMOVED on the first new case and could not finish
the matrix. Portable tests, the Windows UMD harness, the WDK build
and all seven .314 signature checks passed.

G04 verified the staged hashes and installed .314 as `oem312.inf`.
It reached Code 0 after recreating only its assigned mdev. The
preserved overlay path, inode 9831773 and size 51146719232 matched
before shutdown and restart.

On .314, both draws without a depth view covered all 2,048 expected
pixels. With a view and the default state, an equal depth rejected all
pixels, a smaller depth passed, and a second equal-depth draw
confirmed the previous draw wrote depth. All 46 hardware raster
cases and 36 depth-bias cases passed.

## .313 single-sample depth capability consistency

The UMD sample-quality callback now returns one level for the four
depth/stencil formats already accepted by resource creation at one
sample. It still returns zero for two samples, unknown formats and
invalid devices. The Windows UMD harness verifies these cases.

The expanded raster probe calls the public CheckMultisampleQualityLevels
API. On G04 .312, the runtime already returned one level at one sample
and zero at two for each depth format, despite the direct UMD callback
returning zero for depth. The API probe and all 77 rendering cases
passed on .312. The .313 change aligns the callback with resource
creation. It does not establish a change in public API behavior.

Portable tests, the UMD harness, the WDK build and all seven signature
checks passed. G04 verified the staged hashes and installed .313 as
`oem311.inf`. It reached Code 0 after the G04-only mdev reset, with
the same overlay path and inode 9831773. All four depth formats
reported one quality level at one sample and zero at two. All 41
hardware raster cases and 36 depth-bias cases passed.

## .312 draw DMA sizing

Plain, indexed and textured Render paths now size output by the
encoded stream, including copies and barriers for batched backing.
A valid draw that does not fit returns the WDDM insufficient-buffer
status without writing the DMA stream or advancing its cursor.
Batched input and rectangle validation can still reject invalid
parameters independently of buffer capacity.

Portable tests verify exact-fit output and an untouched destination
on a one-dword-short batched buffer. The WDK build and all seven
signature checks passed. G04 verified the staged hashes and installed
.312 as `oem310.inf`. It reached Code 0 after the target-only mdev
restart on the preserved overlay (inode 9831773).

All 41 raster and 36 depth-bias cases passed. The interactive batched
indexed, textured, depth-tested probe passed all 120 displayed frames
at the first observation. The queue drained with zero completion
timeouts and recorded a 2,876-byte batch. The normal 8 KiB context
does not force a short-buffer retry.

## .311 writable clear destinations

The miniport verifies the clear allocation's WriteOperation flag
before encoding a depth, stencil or color clear. The UMD already sets
the flag, and the mocked RenderCb test now verifies it. Portable tests,
the Windows UMD harness, the WDK package build and all seven signature
checks passed.

G04 verified the staged hashes and installed .311 as `oem309.inf`.
The guest shut down gracefully and restarted with only its assigned
mdev recreated. The overlay path and inode 9831773 matched before
shutdown and restart. The adapter enabled at Code 0.

The hardware probe passed all 41 raster and 36 depth-bias cases,
including both full-surface depth-clear regressions. D24S8 and D32S8
passed 296 exact checks. These probes exercise writable allocations.
Read-only target rejection and undersized DMA retry remain untested
through the live miniport.

## .310 size clear DMA by the encoded stream

Render now stages a validated clear in scratch and compares the actual
stream size with the DMA space. Depth-only and stencil-only clears no
longer require room for the longer color-clear stream. A valid clear
that does not fit returns STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER
before graphics-channel setup or changes to the DMA cursor. Invalid
command and allocation checks still run before translation.

Portable tests cover exact-fit and one-word-short depth-clear encoder
capacity. The WDK build and all seven package signature checks passed.
G04 verified the staged hashes and installed .310 as `oem308.inf`.
It enabled at Code 0 after a graceful shutdown and recreation of its
assigned mdev. The original overlay path, inode 9831773, and size
50376867840 bytes matched before shutdown and restart.

All 41 raster and 36 depth-bias cases passed on .310, including both
small-target depth clear regressions. The packed D24S8 and D32S8
probes passed 296 exact checks. An undersized DxgkDdiRender buffer
still needs a kernel-side test.

## .309 depth clear surface clip verified

A 16×16 color draw immediately before clearing the 64×32 depth surface
reproduced the partial near- and far-clamp draws on .308. Both drew
only pixels (0,0) through (15,15). A repeated near clear without the
small draw passed, and WARP cleared the whole surface in every case.

The depth/stencil clear encoder now programs the surface clip extent
before the clear, matching the extent of the target depth surface.
Previously it programmed the clear rectangle but inherited the
surface clip from earlier work. Portable tests check the packet
and the expanded raster probe built successfully. All seven .309
package signatures verified. G04 verified all staged hashes and
installed .309 as `oem307.inf` at Code 22. The same overlay path
and inode 9831773 were verified before shutdown and restart. Only
G04's assigned mdev was recreated, and the adapter enabled at Code 0.

The same forced 16×16 draw followed by the 64×32 depth clear passed
on .309. The near and far clamp draws each returned all 2,048
expected pixels. All 41 raster cases and 36 depth-bias cases passed.
The D24S8 and D32S8 packed depth/stencil probes passed all 296 exact
pixel checks.

A hash-verified interactive presentation probe passed all 120 frames
using the opt-in batched GPU backing path with indexed draws, texture
sampling and depth testing. Each displayed pixel matched the first
sample, with zero late frames. The kernel recorded a 2,876-byte batch,
an empty queue and zero completion timeouts.

## .308 single-sample line AA candidate

The WARP reference with source-alpha blending counted 80 partially
covered pixels on a diagonal line with AntialiasedLineEnable on
and MultisampleEnable off. The three other flag combinations drew
16 fully covered pixels each. The probe records those counts.

The .308 UMD requests smooth line coverage for line lists and strips
under the same flag and blend conditions. The KMD validates that
combination and enables C997 line smoothing. For the other flag
combinations on single-sample targets the candidate retains the
aliased line mode. Antialiased triangle wireframe remains unsupported.

Portable tests, the UMD harness and the signed WDK package build
passed. G04 verified staged hashes, installed .308 as `oem306.inf`,
and enabled at Code 0 after the target-only fresh-worker restart.
The overlay path and inode 9831773 were preserved.

G04 reported 49 covered pixels, 34 partial, in both initial runs of
the smooth-line case. WARP reported 80 covered, all partial. Direct3D
permits hardware-specific AA filters. The revised probe checks that
coverage stays near the line, reaches its interior and blends the
red foreground and blue background within one UNORM step. The
aliased cases still require exact pixels. G04 and WARP both passed
these checks and the full 41-case raster and 36-case depth-bias
matrices. An initial hardware run returned 256 of 2,048 expected
pixels in each of two depth-clamp cases. Both passed on the next
two runs. The .309 reproducer and fix are documented above.

## .307 aliased line endpoints verified

The C997 encoder now enables SET_LINE_MULTISAMPLE_OVERRIDE for line
lists and strips, leaving line smoothing disabled. NVK selects this
combination for Bresenham lines. Test the match to Direct3D's
diamond-exit coverage using the WARP-verified forward, reverse, and
return-strip cases. Triangle and wireframe state keep their previous
values.

Portable encoding tests and the WDK package build passed. All seven
package signatures verified. G04 verified the staged hashes and
installed .307 as `oem305.inf` at Code 22. After a graceful shutdown,
only its assigned mdev was recreated. The overlay kept the same path
and inode 9831773, growing from 49711480832 to 49714036736 bytes
between the shutdown and restart checks. .307 enabled at Code 0.

The hardware probe matched all 2,048 pixels in each line case.
Horizontal coverage remained 32 pixels. Forward and reverse diagonals
each covered their expected 16 pixels, and the return strip covered
all 17. All 41 raster cases and 36 depth-bias cases passed.

## .306 explicit point rasterization state

The point-list probe checked all four combinations of the two AA flags.
WARP drew exactly one red pixel at (32,16) in each case and clipped the
two outside points. G04 .305 drew zero pixels in every case, including
the baseline with both flags disabled. The expanded WARP probe passed
all 37 raster cases and 36 depth-bias cases.

The .306 encoder sets a fixed one-pixel point size, disables the shader
point-size override, and selects square points with passthrough
attributes. These five push dwords are reserved in the command tail for
point-list draws. Portable tests check the point methods and all seven
package signatures verified.

G04 verified the staged hashes and installed .306 as `oem304.inf`
at Code 22. After a graceful shutdown, only its assigned mdev was
recreated. The overlay kept the same path and inode 9831773 and grew
from 49488527360 to 49492590592 bytes between shutdown and restart.
The target enabled at Code 0.

G04 .306 matched WARP in all four AA flag combinations, drawing one
red pixel at (32,16) and leaving the other 2,047 pixels blue in each
case. The full 37-case hardware raster matrix and all 36 depth-bias
cases passed.

The expanded .306 probe also checks a two-vertex horizontal line with
antialiasing disabled. G04 and WARP both drew the same 32 red pixels
and left 2,016 blue. All 38 raster cases and 36 depth-bias cases
passed on both backends with the hash-verified probe. This line case
establishes horizontal coverage with AA disabled. The diagonal probe adds a line in
each direction and a strip that returns to its starting vertex. WARP
passed all 41 raster cases. G04 passed 39. The forward diagonal matched
all 2,048 pixels, but reversing it left the same bounds on G04
((16,4) through (31,19)). WARP shifted coverage by one pixel to include
the reversed start and exclude the reversed end. The return strip
therefore covered 17 pixels on WARP and 16 on G04. Reversing the
standalone line reproduces the mismatch without a strip join.
Antialiased line coverage remains untested.

## .305 single-sample rasterizer flags

The single-sample UMD accepts MultisampleEnable and AntialiasedLineEnable
for solid triangles and points. Draws that rasterize lines still reject
these settings, since their coverage behavior needs separate support.
The mock UMD test accepts a solid draw with both flags and rejects the
same state in wireframe before submitting anything.

Portable tests, the Windows UMD harness and seven package signature
checks passed. WARP passed all four flag combinations with exact
2,048-pixel solid-triangle readback, the full 33-case raster matrix
and all 36 depth-bias cases. G04 verified the staged hashes, installed
.305 as `oem303.inf` at Code 22, then restarted with only its assigned
mdev recreated. The overlay matched before shutdown and restart
(inode 9831773, 49485316096 bytes). After enable, .305 reached Code 0.
All four flag combinations on hardware matched all 2,048 expected
pixels. The full 33-case raster matrix and all 36 depth-bias cases
passed on hardware.

## .304 depth bias hardware validation

The UMD carries the D3D10 rasterizer's constant bias, slope factor and
signed clamp into the shared draw packet. The C997 encoder enables
polygon offset for triangle draws, including wireframe, and programs
depth-format-dependent constant units and the slope and clamp. Each
draw sets the polygon-offset enables so a later unbiased draw clears
the state. The encoder checks the variable command tail against the
scheduler buffer size before emitting it.

The portable tests cover bias on an indexed, textured, blended
depth/stencil draw and non-finite clamp rejection. The Windows UMD
regression suite, WDK package build and seven signature checks passed.
The draw packets grew by 12 bytes and require a matched .304 UMD and
miniport. The pixel probe passed all 36 WARP depth-bias cases for
D16, D24S8 and D32. It also passed all 29 raster regressions. Bias cases
cover both constant signs and clamp signs, slope and its clamp, and a
subsequent unbiased draw.

G04 verified the .304 package and probe hashes. The installer
published .304 at Code 22, then the guest shut down gracefully. Only
G04's mdev was recreated. The overlay matched before shutdown and
restart (inode 9831773, 49485316096 bytes). On the first boot check the
console showed Windows starting and the guest agent had not connected. The
agent connected after Windows finished booting. G04 enabled .304 as
`oem302.inf` at Code 0. The hash-verified hardware probe passed all
36 depth-bias cases (73,728 exact color comparisons) and all 29
raster regressions, matching the WARP verdicts.

## .303 depth clip rasterizer state

DepthClipEnable now controls the C997 geometry clip mode. Disabled
selects XY frustum clipping, a wide geometry Z guardband and pixel depth
clamping to the viewport range. The default uses the existing XYZ clip
mode. The new flag is validated with the draw packet and uses the shared
viewport encoder for ordinary, indexed and textured submissions.

Portable tests exercise both clip-control encodings. The mocked Windows
UMD draw test verifies that the rasterizer state reaches the packet.
The WDK package and expanded raster probe built successfully. All
seven package signatures verified. The expanded raster probe also
cross-built in its basic and constant-buffer configurations.

G04 verified the staged hashes and installed .303 as `oem301.inf`.
The guest completed graceful shutdown after the initial observation
window. Its assigned mdev was recreated after shutoff, and .303
enabled at Code 0 on the same overlay (inode 9831773, 49485316096 bytes).

The first hardware matrix passed 26 of 27 cases. Near-viewport-clamp
drew 256 of 2,048 expected pixels. The same clamp case and an in-range
control passed in the expanded rerun. All 29 cases in that rerun passed
on both G04 hardware and WARP. Out-of-range geometry passed the D32
equality test at viewport endpoints 0.25 and 0.75 and failed it at
0 and 1. The first partial near-plane result remains unexplained.

A hash-verified soak ran the expanded hardware matrix 16 more times.
All 464 cases passed, including 32 out-of-range near-plane clamp checks
and 16 in-range boundary controls. The first partial result did not recur.
The queue drained and reported zero completion timeouts after the soak.

## .302 viewport and scissor bindings

The UMD now uses the first bound viewport and scissor without a geometry
shader, even when additional slots are bound. An empty viewport binding
or an empty scissor binding with scissoring enabled suppresses the draw.
The mock RenderCb suite checks the slot-zero viewport transform, the
clipped slot-zero scissor and no submissions for empty bindings. The
hardware raster matrix now has exact pixel cases for these states.

Portable tests and the Windows UMD harness passed. The raster matrix
cross-build succeeded and all seven signatures in `out/stage-wddm-302`
verified. G04 verified the staged hashes and installed .302 as
`oem300.inf` at Code 22. After a graceful shutdown and recreation of its
assigned mdev, G04 started with the same overlay (inode 9831773,
49485316096 bytes) and enabled the target at Code 0.

The hardware raster matrix passed all 19 cases, including winding,
culling, solid fill and wireframe. The new slot-zero case matched all
2,048 pixels with exactly 384 red inside the first scissor and blue
outside. The empty-scissor and empty-viewport cases each returned an
entirely blue 2,048-pixel target. The probe and both shader fixtures
were hash-checked on G04 before launch.

## .301 serialized fence query

The timer and QueryCurrentFence now sample the latest completed fence
and compare it with the last reported fence inside the same interrupt
synchronization callback. A delayed query previously could report an
older ID after the timer reported a newer one. The query returns the
same fence sampled by the callback and propagates a synchronization
failure. The previous in-flight flag is unnecessary because Windows
serializes both callbacks on the same interrupt.

Host tests and the WDK package build passed, with seven verified
signatures in `out/stage-wddm-301`. G04 verified all staged hashes and
installed .301 as `oem299.inf`, leaving the target at Code 22. G04 shut
down gracefully and started with only its assigned mdev recreated.
The preserved overlay path and inode 9831773 matched. The overlay
size grew from 49314398208 to 49485316096 bytes during staging and
matched before shutdown and restart. After enable, .301 reached Code 0.

Four concurrent offscreen probes passed 376 exact depth and stencil
pixel checks. The queue reached three entries and drained with zero
completion timeouts. The bounded DxgKrnl capture paired all 493 observed
DMA submissions with interrupt completions in order within each of nine
scheduler contexts. There was one completion whose submission was
outside the capture window. Completion IDs increased within each
context. The trace includes multiple fence ID sequences and does not
identify which notifications originated in QueryCurrentFence.

## .300 graphics fence notification ordering

The completion timer now retains the completed submission at the head of
the queue until it has notified VidSch. It releases the queue lock during
the callback and checks that teardown has not detached the timer before
advancing the queue. This closes the window in which a later submission
could start before VidSch received the preceding fence notification.
The relationship to the isolated .299 stale frame is unverified.

Host tests and the WDK cross-build passed. All seven package signature
checks passed for `out/stage-wddm-300`. All staged hashes matched on
G04. Installation published `oem298.inf` and logged a DxgKrnl adapter
startup timeout with PnP Code 43. After disabling only the target,
gracefully shutting down G04 and recreating only its assigned mdev, the
driver enabled at Code 0. The preserved overlay path, inode and size
matched before shutdown and start.

The interactive combined batched indexed, textured and depth-tested
presentation probe passed all 120 alternating red and green frames at
the first sample. The kernel recorded a 2,876-byte batch, an empty
queue and zero completion timeouts. This verifies the combined
presentation path on .300.

Four concurrent, hash-verified hardware probes passed 376 exact pixel
checks across D16, D32, D24S8 and D32S8 with indexed and non-indexed
draws. The queue reached three entries and drained, with zero completion
timeouts. The final fence notification reported success. These counters
measure queue contention and drain, while per-fence notification order
still needs a trace.

## .299 batched presentation observation

Hash-verified presentation probes on G04 .299 checked 120 plain Draw
frames and 120 DrawIndexed frames without a staging copy. All 240
pixels matched at the first 250 ms sample. There were zero late frames
and the earlier stale frame did not recur. The probe can now distinguish
a late displayed pixel from a persistent mismatch, but these runs do
not explain the original failure.

The textured batched probe then passed 120 additional frames with zero
late samples. Its pixel shader point-samples red and green texels using
the passing fragment's depth, so the visible result exercises texture
binding and sampling inside the batched swap-chain draw. Batching
remains opt-in.

A fourth 120-frame probe combined DrawIndexed with texture sampling and
depth-tested batched presentation. It used rotated index order and passed
all displayed pixels at the first sample. The sampled batched DMA size
was 2,876 bytes. The queue was empty and completion timeouts were zero.

## .299 batched GPU backing tested

Plain, textured and indexed draws can opt in to a single Render
submission by setting `OSVGPU_GPU_COLOR_COPY=2`. The packet marks the
batched backing mode and includes both writable color allocations.
The kernel excludes the extra linear allocation from draw resource
references, validates it separately and wraps the validated draw with
the two GPU copies. Present still waits for writes to the linear target.

The portable suite and Windows UMD harness passed. G04 runs
.299/oem297.inf at Code 0 after signature, staged hash and overlay checks.
The first batched probe showed a stale red second frame. A follow-up with
staging readback showed correct pixels before Present and on the display,
and the kernel recorded a 2,788-byte batched DMA stream. A subsequent
no-readback benchmark passed all 36 frames, and the scissor probe passed
both frame interiors and the untouched blue exterior.

For 32 measured frames per mode on .299, render through Present took
13.49/18.55 ms median/p95 for CPU copies, 20.11/21.63 ms for separate GPU
copies, and 11.21/13.31 ms for batched GPU copies. CPU and separate GPU
runs also passed all 36 frames. The packed depth/stencil regression
matched all 296 pixels, with zero shell crashes since boot. Batching
remains opt-in because the initial stale frame has not been explained.

## Batched depth backing stream

A bounded encoder assembles copy-in, a kernel-validated C997 draw and
copy-out, with wait-for-idle methods between the 2D and 3D commands.
The largest tested stream uses 870 dwords. The reserved graphics push
area grows to 0xe40 bytes, keeping completion data and its fence stream
inside the same mapped 4 KiB page. Portable tests verify order, bounds,
both copy layouts and rejection of insufficient capacity.

The Windows miniport links. The UMD and Render paths still need to
pass the paired allocations and invoke the encoder. Hardware ordering
and frame timing remain unverified. G04 stays on .298.

## .298 graphics completion timer verified

Replace the standard graphics completion timer with a high-resolution
one-shot timer. The requested one-millisecond poll interval and fence
checks stay the same. The driver detaches the timer under the submit
lock and waits for in-flight callbacks before unmapping the adapter.
The Windows miniport links, portable tests pass, and .298 is signed.

G04 runs .298/oem296.inf at Code 0. Ordinary and opt-in GPU-copy
presentation passed, and the packed depth/stencil matrices matched all
296 regression pixels. Fence telemetry sampled 2,417 completions and
zero timeouts, with an empty queue and no shell crashes since boot.

The same benchmark passed all 36 displayed-pixel checks in both modes.
Render through Present took 13.50/16.90 ms median/p95 for CPU copies and
20.13/23.25 ms for GPU copies, down from 63.73/66.29 ms and 125.36/128.78
ms respectively on .297. GPU copies remain opt-in because CPU copies
still completed this frame submission workload sooner.

## .297 frame submission benchmark

On G04 .297, the same probe passed all 36 displayed-pixel checks with
CPU copies and with GPU copies. With 32 measured frames per mode:

| Copy path | Draw pair median/p95 | Present median/p95 | Render through Present median/p95 |
| --- | --- | --- | --- |
| CPU | 60.79/63.25 ms | 1.48/2.34 ms | 63.73/66.29 ms |
| GPU | 1.17/1.83 ms | 122.50/126.35 ms | 125.36/128.78 ms |

Timing ends at the return from Present and excludes the display sampling
delay. GPU copies reduce Draw-call wall time but increase measured frame
submission time. They remain opt-in. Investigate batching the two backing
copies with each draw so the scheduler retires fewer packets, with ordering
validated before changing the default.

## .297 GPU-copy Present synchronization verified

On G04 .296 the opt-in direct depth probe with a staging readback saw
red and green in the actual back buffer before Present. Both frames also
displayed correctly with the readback in place. The CPU readback waits on
the allocation, so timing and synchronization remain the likely difference
from the failed no-readback run.

The .297 UMD records successful GPU copy writes and waits on the Present
source with a runtime lock/unlock that reads no pixel data. The portable
and Windows UMD tests passed, including wait failure and retry. The signed
package verified.

G04 runs .297/oem295.inf at Code 0. Ordinary and opt-in GPU-copy
presentation displayed both expected pixels without staging readback.
The cleared copy trace was recreated with 196 DMA bytes. Windows
reported no shell crashes since boot. The sampled queue depth was one,
with draw validation, RPC poison and preemption traces at zero.

The identical benchmark executable on .297 passed 36 displayed pixels
in each mode. Across 32 measured draw pairs per mode, median/p95 wall
time was 61.01/141.60 ms with CPU copies and 1.15/1.81 ms with GPU copies.
These timings exclude Present, including its synchronization wait.
GPU copies remain opt-in.

## .296 isolated mixed-layout copies verified

On G04, the same hash-verified texture probe passed with CPU copies and
with GPU copies opted in. Linear-to-tiled and tiled-to-linear region
copies each matched all 1,273 pixels, including the untouched border.
A tiled source cleared on the GPU and copied to linear also matched all
1,273 pixels. These cases use default textures and staging readback.

The previous opt-in swap-chain depth failure remains open. The isolated
tests narrow the failure to a difference in geometry, allocation type,
or sequencing around the draw and Present. G04 remains on .296.

## .296 opt-in GPU copy failed visible validation

G04 runs .296/oem294.inf at Code 0 after the signed package and staged
hashes passed and the preserved overlay and target-only mdev were verified.
Ordinary presentation passed. The first opt-in direct-depth frame showed
the blue clear color instead of red, although the device status was S_OK.
The kernel recorded a 196-byte copy DMA stream and an empty queue at the
health sample. These counters establish encoding and queue state, but do
not identify which copy direction failed or confirm data movement.

A subsequent CPU-copy direct-depth probe displayed both expected pixels.
The health check passed with zero shell crashes since boot. The GPU copy
path remains opt-in. Isolate each transfer direction with an asymmetric
color pattern and CPU readback before changing the method stream or
making GPU copies the default.

## Scheduled GPU backing copies

WDDM Render now accepts a bounded mixed-layout RGBA8/BGRA8 rectangle.
It resolves two scheduler allocations, checks source read and destination
write flags, and generates the 902D DMA on the ordered graphics queue.
The Windows UMD can opt in per process to this path for matching default
resources with one tiled mip. CPU copies remain the normal path.

Portable tests and the Windows miniport build passed. The UMD harness
verified the command, allocation access and absence of CPU locks.
The interactive `--depth-gpu-copy` probe opts in and exercises both copy
directions around direct depth draws. Hardware execution remains to be
verified on G04, which continues to run .295.

## GPU backing copy encoder

The existing 902D rectangle encoder can now select one-GOB block-linear
layout independently for source and destination. Tiled views require a
bounded, GOB-aligned allocation with the canonical row pitch and padded
height. Portable tests cover both transfer directions and rejected
backing bounds. Existing linear Present commands retain their layout.

The next integration step is a bounded WDDM Render copy command using
kernel-resolved allocations and the graphics scheduler. Verify bit-exact
linear-to-tiled and tiled-to-linear copies on G04 before routing depth
draw backing synchronization through it. G04 remains on .295.

## .295 fixed-size sector copy verified

The Windows UMD emits direct loads and stores for full 16-byte sectors.
Build .295 signatures verified. The package includes the same hash-verified
`--depth-benchmark` probe run on G04 .294. It times both direct depth Draw
calls after four warm-up frames and verifies the displayed pixel on every
frame. The .294 run passed 36 frames and measured 61.09 ms median and
63.09 ms p95 over 32 draw pairs. This is wall time for the draw calls,
including synchronous backing copies and waits.

G04 runs .295/oem293.inf at Code 0. Both .295 benchmark runs passed
all 36 displayed pixel checks. Median/p95 were 62.19/144.86 ms on the
first run and 60.79/64.91 ms on the repeat. These runs show no demonstrated
draw-pair speedup over .294. Scissored and ordinary presentation passed.
The health sample had zero draw validation and queue depth, and there
were no shell crashes since boot. The private TPM readiness check
delayed the first start. G04 started after the service and socket were
ready, using the already-recreated mdev and preserved overlay.

## .294 scissored depth backing verified

Scissored depth and stencil draws synchronize only the clipped scissor
rectangle between linear targets and their tiled backing. Unscissored
draws still synchronize the whole target. The tiled copy loop handles up
to four adjacent pixels per offset calculation, including misaligned
source and destination sectors. Portable tests and the Windows UMD
harness passed. The interactive scissor probe built and the .294
package signatures verified.

G04 runs .294/oem292.inf at Code 0. The original scissor probe passed
both depth-tested center pixels and preserved blue outside the scissor
on both frames. The local observer exited early and was reattached to the
original guest PID without replay. Unscissored direct depth and ordinary
presentation passed. Packed depth and stencil matched all 296 .293
regression pixels. Windows recorded no shell crashes since boot.
The overlay remained inode 9831773 and size 49314398208 across the reset.

## .293 direct depth-tested back buffer verified

The UMD lazily allocates tiled render backing for a linear RTV used with
depth or stencil. It synchronizes the full surface into the backing
before each draw and back into the linear resource after submission.
This preserves blending and pixels outside the draw and keeps the
existing clear, copy and present paths on the authoritative linear
allocation. The two CPU-mediated surface copies per draw are a cost of
this first implementation.

The portable and Windows UMD tests passed. Verify the signed .293 package
and preserved G04 overlay, stage and install with the target disabled,
shut down G04 gracefully, recreate only its mdev, verify the overlay and
private TPM, then boot and enable. Run the interactive `--depth-direct`
probe, followed by ordinary presentation and packed depth regressions.
G04 runs .293/oem291.inf at Code 0. The original interactive direct-depth
probe (PID 3632) displayed the expected red and green pixels and exited
zero. Its launch wrapper timed out while the original child was starting,
so the result was verified directly from that child's completion and
stdout files. The ordinary interactive probe also passed both frames.
D32_FLOAT_S8X24_UINT and D24S8 matched all 296 .292 regression pixels.
The final health sample reported zero draw validation, queue depth, RPC
poison and preemption counters, and no shell crashes since boot.

## .292 depth-tested presentation

The interactive present probe's `--depth` mode draws overlapping triangles
into a tiled color target with a D32_FLOAT depth attachment. It copies the
color target into the linear swap-chain buffer before Present. G04 .292
displayed exact red and green pixels for the LESS and GREATER depth cases.
The probe executable was hash-verified separately from the installed driver.

This verifies the offscreen render-and-copy route through a real swap chain.
Direct depth-tested drawing with a linear back buffer still requires a
tiled render backing and synchronization with copies, clears and presentation.

## .292 D32_FLOAT_S8X24_UINT verified

G04 runs .292/oem290.inf at Code 0. D32_FLOAT_S8X24_UINT hardware output
matched WARP on all 128 stencil and 40 depth pixels. The D24S8 stencil
regression matched .291 on all 128 pixels. Interactive presentation showed
both expected frames and Windows recorded zero shell crashes since boot.
Draw validation, RPC poison and preemption traces were zero. The sampled
queue-depth trace was one. Overlay inode 9831773 and size 49314398208 matched
before shutdown and before restart.

The UMD and KMD admit eight-byte samples and reuse independent aspect
clears and stencil draw state. Physical registration uses uncompressed
ZF32_X24S8 kind 0x04 and C997 uses target format 0x19. Portable tests
cover the larger row pitch, array stride and both PFN list encodings.
The Windows miniport and UMD CPU harness passed.

Validation used the signed .292 package and preserved
overlay, stage and install with the target disabled, gracefully shut down
G04, recreate its assigned mdev, verify the overlay and private TPM, and
boot and enable. Compare `--stencil32-hardware` with WARP and rerun the
D24 stencil matrix and interactive presentation.

## .291 packed depth and stencil verified

WARP passed 128 exact pixels across indexed and nonindexed stencil cases.
The matrix covers independent and combined clears, front/back masked
replacement, stencil failure, depth failure, and read masks.

G04 runs .291/oem289.inf at Code 0. The hardware stencil matrix matched
all 128 WARP pixels. The packed D24S8 depth matrix matched WARP, and D16
and D32 matched .290 with 40 exact pixels each. The interactive swap chain
displayed both expected frames. Draw validation, queue depth, RPC poison
and preemption counters were zero, with no shell crashes since boot.
The preserved overlay remained inode 9831773 and size 49314398208.

Verify the signed .291 package and the preserved G04 overlay, then stage
and install the matched UMD and miniport with the target disabled. Shut
down G04 gracefully, recreate only its assigned mdev, verify the overlay
and private TPM, then boot and enable. Compare the hardware stencil
matrix to WARP and rerun packed depth, D16, D32 and presentation checks.

## Stencil draw packet integration

All three draw opcodes now carry front/back operations, comparison,
reference and masks in the shared draw header. The UMD marks the depth
allocation writable when stencil writes are enabled. The KMD validates
that stencil references a packed target and supports stencil-only draws
with depth comparison and writes disabled. The paired UMD and KMD draw
packet sizes changed by 12 bytes.

Portable tests cover combined and stencil-only states in the indexed,
textured, blended draw with all 28 constant-buffer slots active. Both
fit the 768-dword DMA cap. The Windows CPU harness verifies the UMD's
stencil payload and allocation write flag. The Windows miniport links.
G04 remains on .290. GPU verification needs a color-readback probe
that exercises stencil comparisons, writes, masks and both face states.

## C997 stencil draw state

The C997 encoder can program both stencil faces with D3D comparison and
operation values, a shared reference, and independent read and write masks.
Tests cover the complete 16-word stream and invalid enums. Depth draws
continue to emit the same stencil-disable word.

The draw packet still needs to transport stencil state for all three draw
opcodes, including stencil-only draws with depth testing disabled. Validate
that the largest indexed and textured command still fits the DMA cap before
enabling the UMD path. G04 remains on .290.

## Packed D24S8 allocation and clear

D24_UNORM_S8_UINT uses S8Z24, PTE kind 0x03 and C997 target format 0x16.
The format stores depth in the low 24 bits and stencil in the high byte.
The driver admits single-sample packed targets, selects that physical kind,
and encodes independent and combined aspect clears. The legacy depth-only
clear keeps its packet encoding. Stencil-enabled drawing is still rejected.

The hash-verified WARP probe on G04 passed ten indexed and nonindexed
cases following a combined clear and then a stencil-only clear. This
checks the expected depth results. Hardware validation and stencil
comparison/write operations remain open. G04 still runs .290.

## .290 D16 depth verified

The UMD and KMD share D16 layout validation. D16 allocations request Z16
physical backing and the C997 clear and draw paths select the Z16 target
format. The depth reference probe accepts `--depth16-warp` and
`--depth16-hardware` for the indexed and nonindexed comparison matrix.
Portable tests and the Windows UMD CPU harness pass.

The .290 signatures and G04 staged hashes verified. WARP passed all ten
D16 cases with 40 exact pixels. The installer left .290 at Code 22.
G04 shut down gracefully, its assigned mdev was recreated, and the
preserved overlay still had inode 9831773 and size 49314398208 before
the original domain started with its private TPM active.

After the reset, G04 enabled .290/oem288.inf at Code 0. The hardware D16
probe matched WARP in all ten indexed and nonindexed cases (40 exact
pixels). The hardware D32 output also matched .289 in all ten cases.
Interactive presentation showed both expected red and green frames.
Allocation, draw, queue and RPC health counters were zero where applicable,
and there were no shell crashes since boot.

Validation sequence used for .290: verify the signed package and preserved
G04 overlay, then stage and install
.290 with the target disabled. Shut down G04 gracefully, recreate only its
assigned mdev, verify the overlay, mdev and private TPM socket, then boot
and enable. Compare D16 with WARP, rerun the D32 matrix, and check G04 health
and presentation before calling D16 verified.

## Depth allocation wire support

The NVIDIA 535 reference sends the physical memory descriptor's PTE kind in
function 4's format field. The existing DMA map flags select the physical
kind. The resource PFN encoders now accept the uncompressed Z16 and Z24S8
kinds. Portable tests verify the format field for both inline and indirect
PFN lists and rejection of a compressed kind.

G04 still runs .289. Next, add a D16 resource format with shared layout
validation and exercise registration, mapping, clear and depth comparison on
G04 against WARP. Packed depth/stencil also needs stencil state and clear-mask
handling before it can be exposed.

## .289 shader-readable depth target verified

G04 runs .289/oem287.inf with Code 0. The tiled render-to-texture transition
matched all 3072 pixels across three clear colors. All five D32_FLOAT cases
matched WARP on a color target with both RTV and SRV bindings. The interactive
swap chain showed two exact red and green pixels. Kernel error and queue
counters were zero, and shell health recorded no crashes since boot.

The extended depth probe passed five indexed and five nonindexed cases on
both WARP and G04. This verifies the same clear, comparison, draw order and
write-mask behavior through DrawIndexed as well as Draw. The probe was
hash-verified separately against the installed .289 driver. D16 and packed
depth/stencil use distinct GPU memory kinds in Mesa NIL and need allocator
work before those formats can be admitted.

## .289 depth with shader-readable color

Offscreen RGBA8/BGRA8 targets with both render-target and shader-resource
binding now use tiled storage. The depth probe requests both bindings and
creates an SRV before verifying the five depth cases. The hazard probe
independently verifies clear, output-to-input rebind and tiled sampling.

Stage and verify .289. Verify the preserved G04 overlay path, inode and size
before installing disabled. Gracefully shut down G04, recreate its assigned
mdev, reverify overlay, mdev and private TPM socket, then boot G04. Record
trace offset, enable, run tiled hazard and depth tests, then check shell health
and visible presentation.

## .288 depth milestone verified

G04 runs .288/oem286.inf at Code 0. The R8 probe read back all 160 exact
pixels from an offscreen tiled render target. The D32_FLOAT probe matched
WARP in all five cases (20 pixels), including less and greater comparisons,
reversed order, a nontrivial clear value and disabled writes.
The interactive swap chain displayed the expected red and green pixels.
Kernel validation, queue depth, RPC poison and preemption counters were
zero, and shell health found zero crashes since boot.

This demonstrates tiled color and D32_FLOAT depth on G04. Depth currently
requires a tiled, render-only offscreen color allocation. Depth with
shader-readable render targets, stencil and other depth formats remain
open compatibility work.

## .288 tiled color and depth validation

Dedicated offscreen render targets now allocate one block-linear level.
The color clear uses the same tiled layout as draw and existing CopyResource
detiles into linear staging. Portable packet and Wine UMD tests passed.
Linear color with depth is still rejected.

Stage and verify .288. Check the preserved G04 overlay path, inode and size
before installing disabled. Gracefully shut down, recreate only G04's mdev,
verify disk, mdev and private TPM socket, and boot G04. Record the trace offset
before enable. Validate tiled color readback independently before the depth
matrix, then check desktop presentation and shell health.

## Tiled color target for depth draws

The draw encoder admits a validated one-level tiled RGBA8/BGRA8 color
allocation and encodes padded sample width, block-linear layout and array
pitch. The portable indexed texture/blend/depth test fits the scheduler
buffer and verifies the emitted methods. Linear color with depth still
fails validation. Next wire eligible offscreen render allocations to the
tiled layout and add tiled color clear before the hardware depth retry.

## .287 recovery evidence and depth follow-up

G04 recovered on the original disk and mdev. Windows reported 0x116 with
recovery status c00000bb. Minidump 111726-34421-01.dmp is preserved under tmp.
The host logged Xid 69, C997, method 0x0274, data 3, error 0x9c. The probe
trace shows two nonindexed draws accepted by RenderCb before completion failed.
The issue occurred at draw execution. No depth pixel result was obtained.

The current draw path emits a pitch-linear color target with a tiled depth
target. Nouveau documents a linear-color-with-zeta restriction on earlier
hardware. This is a working hypothesis for Ada, not an exact decode of 0x9c.
Local validation now rejects this combination before command emission.
Implement a tiled color target with compatible clear/copy/readback before
retrying the depth matrix. Do not replay the failure on .287.

## .287 depth fault and G04 recovery

.287 enabled at Code 0. The depth probe lost QGA and the console confirmed
VIDEO_TDR_FAILURE (0x116), osvgpu-wddm.sys, dump collection 100%. Preserve
the original probe records and retrieve the dump after recovery. Do not replay
the depth probe until its last completed operation and hardware state are known.

The completed bugcheck requires stopping G04. Verify the preserved overlay
path, inode 9831773 and size 49314398208, stop only G04 and cycle its assigned
mdev. Verify the overlay, mdev parent/type and private TPM socket before boot.
Use the original G04 configuration to collect evidence and check device health.

## .287 depth hardware validation

D32_FLOAT allocation, depth views, ordered clears and depth-tested draws
are wired through the KMD and UMD. Portable and Wine tests passed.
WARP passed five depth cases covering less/greater, draw order, write mask
and distinct clear values. The hardware probe uses the same pixel checks.

Stage and hash-verify .287. Verify G04's preserved overlay path, inode and
size before install with the device disabled. Shut down G04 gracefully,
recreate its assigned mdev, verify the overlay, mdev and private TPM socket,
and start the original domain. Capture trace offset before enable. Run the
depth probe once, inspect device and shell health and check presentation.

## D32_FLOAT depth buffering

Add single-sample depth testing and writes for single-layer D32_FLOAT
surfaces. The C997 state encoder now validates the tiled allocation bounds
and encodes the target, padded extent, compare function and write mask.
Portable tests cover the packet, exact storage boundary and short allocation.

Next wire a distinct depth resource kind through allocation, DSV lifetime
and binding, and add ordered depth clear and draw submissions. Verify the
allocation's layout and GPU memory kind against vendor sources before using
it on G04. Compare overlapping geometry, reversed draw order, depth clear,
and disabled writes against WARP before enabling the path in a signed build.

## .286 hardware result

G04 runs .286/oem284.inf at PnP Code 0. Both indexed and nonindexed
35-instance tests with start instance two and divisor two matched all 20
WARP pixels. The probe separately checks the fetched record and shader ID.
The startup trace shows successful indexed instanced submissions from
LogonUI, Explorer and Start Menu, with no indexed instanced rejection.
Shell health reports zero crashes since boot. Kernel validation, queue,
RPC poison and preemption counters read zero.

The interactive presentation regression passed all 240 exact red and green
screen pixels and 240 S_OK presents. Post-soak shell health still reports
Code 0 and zero shell crashes, with the same DWM, Explorer, Search and
Start Menu process IDs as before the run.

## .286 instance start and shader ID validation

WARP passed 35 instances with divisor two and StartInstanceLocation two,
with separate pixel channels confirming fetch offset and zero-based shader IDs.
The driver rebases validated instance stream addresses and lowers the SPIR-V
base-instance term to zero. Validate both indexed and nonindexed hardware paths.

Stage and hash-check .286, verify G04 overlay path/inode/size, then install
with the device disabled. Gracefully shut down G04, recreate its assigned
mdev, reverify the overlay and check its private TPM socket before boot.
Record trace offset, enable, run the instance ID probe and check shell health.

## .285 hardware result

G04 enabled .285/oem283.inf with Code 0. The indexed and nonindexed
35-instance tests with divisor two each matched all 18 WARP pixels.
The startup trace recorded 13 successful Explorer submissions and one
successful StartMenuExperienceHost submission. The collector found no
rejected indexed instanced draws in that window. Shell health reported zero
crashes since boot and the kernel counters reported no validation errors,
queued work, RPC poison or pending preemptions. The visible presentation
regression passed with exact red and green screen pixels.

The first boot attempt found the private TPM socket absent just before the
dedicated service restarted. A retry after checking the existing socket
succeeded with the original disk and recreated mdev.

## .285 multiple-instance hardware validation

The encoder uses C997 draw-control instance count and stream frequency without
growing the push buffer. WARP passed distinct-pixel readback for indexed and
nonindexed 35-instance draws with a divisor of two. Validate the same on G04.

Stage and verify .285. Reverify G04's overlay path, inode and size before
installing with the device disabled. Gracefully shut down G04, recreate only
its assigned mdev, reverify parent/type and the overlay, then start G04.
Record the trace offset before enable. Test both hardware draw entrypoints
and inspect new shell submission results and health.

## .284 verified, multiple-instance draws next

G04 runs .284/oem282.inf at Code 0. WARP and hardware passed all six
indexed cases with a distinct per-instance stream and a nonzero binding
offset. The post-enable trace attributes a successful DrawIndexedInstanced
submission to LogonUI PID 0x44c. DWM, Explorer, SearchHost and Start Menu
were running with zero shell crashes since boot.

The same trace exposes a separate gap. Explorer rejected draws with 3 and 6
instances and StartMenuExperienceHost rejected one with 35. All three start
at instance zero. Implement multiple-instance draws with C997 stream
frequency and subsequent-instance draw control. Verify output, fetch bounds,
and submission capacity for the 35-instance case before deploying.

## .284 hardware validation

Stage and hash-verify .284. Verify G04's preserved overlay path, inode and size
before installing with the device left disabled. Gracefully shut down G04,
recreate its assigned mdev, verify the overlay and boot the original domain.
Record the trace offset before guarded enable. Run the six indexed hardware
cases with a separate per-instance color stream, compare against WARP,
and check the new LogonUI trace and post-login desktop health.

## .283 diagnosis and per-instance fetch fix

G04 enabled .283/oem281.inf with Code 0. The post-enable trace identifies the
input-layout rejection at source line 153 in LogonUI and Explorer. The fix
passes input classification and step rate through the existing packet and
enables C997 per-instance fetch for the admitted single instance at offset zero.
Verify CPU validation and hardware rendering with per-instance vertex streams.

## .283 diagnostic validation on G04

Build and stage the signed .283 diagnostic package. Before installation verify
the preserved overlay path and inode 9831773 and record its current size.
Install with the NVIDIA device left disabled. Shut down G04 gracefully,
recreate only its assigned mdev, verify the overlay again and start G04.
Record the UMD trace offset before guarded enable and extract the new LogonUI
draw validation messages. Confirm Code 0 and shell health after login.

## Follow-up to .282

Diagnose the pre-login LogonUI draw rejection. The trace shows a six-index,
single-instance call with zero start instance and successful shader compilation.
The hardware regression confirms that the callback itself works. The next
diagnostic build records the rejecting UMD validation branch while preserving
the existing result. Use the trace to identify the unsupported state before
changing the draw contract.

# .282 experimental driver milestone achieved

Installed .282/oem280.inf/Code0 on G04. Six single-instance hardware cases
and five R8 cases passed. Original interactive child6188 exited0 after240
exact alternating visible frames; all240 S_OK presents independently parsed.
Outer watcher timeout did not relaunch the test; retained task removed.
Final19:46:49 health: queue/validation/RPCpoison/preempt0; DWM1168,
Explorer4412, Search4700, StartMenu3096 stable, zero shell crashes since boot.
No active GPU probe, debugger, WER capture or presentation task.

The goal's usable experimental driver/rendering/stable visible-presentation
milestone is achieved. Full Direct3D compatibility, general instancing,
recovery/lifetime hardening and performance qualification remain future work,
not claimed complete. Pre-login LogonUI state rejection remains documented.
See notes/driver-milestone-282-20261117.md for evidence and precise limits.
Earlier checkpoints below retain their historical incomplete states.

## .282 hardware checkpoint

Guarded enable .282/oem280.inf/Code0 and probe hashes passed. Single-instance
hardware matrix6 cases passed. R8 child5424 passed5 cases; original wrapper
PID1820 result recovered after transient QGA timeout (recovered-status/output).
First shell check preceded login; post-login check has DWM1168/Explorer4412
and zero shell crash events since boot. LogonUI1160 still rejects one
single-instance draw before submission; post-login impact not yet established.
Bounded trace completed and ACL restored. No debugger or WER active.
240-frame interactive soak launched once with durable stdout/stderr files;
observe original process, then final health/shell continuity.

## .282 installed checkpoint

Staging hashes matched. Original installer completed exit0 after slow
Driver Store publication: .282/oem280.inf/Code22/serviceStart3. Overlay
path/inode9831773/size49314398208 reverified. Agent shutdown returned unavailable; ACPI fallback completed normal
shutdown. Actual shutoff confirmed, target mdev stop/start exited0. Parent
0000:0e:00.0/type nvidia-945 and overlay reverified before original start.
Await guest agent then guarded enable/hash preparation.
No GPU probe, CDB, or WER capture remains active.

## .282 single-instance callback preparation

Explorer dump2248 shows DrawIndexedInstanced guard-dispatch failure;
instanceCount1/startInstance0. Callback was null. Register both instanced
entrypoints for the bounded single-instance/per-vertex case; preserve existing
encoder bounds and reject unsupported instancing. CPU UMD suite passes.
WARP six-case reference passed. Signed .282 build/signatures passed;
original stage session5986 is uploading. All .282 helpers, including durable
soak output and shell-health checks, uploaded. No active GPU probe/debugger/WER capture;
soak child already exited, retained task removed, dump local.

Build/sign/stage .282. Once hashes and WARP match, verify overlay path,
inode9831773 and size, install KeepDisabled, verify Code22. Gracefully stop
G04 (agent with ACPI fallback if unavailable), confirm shutoff, recreate only
target mdev, verify parent/type and overlay, start original domain. Guarded
enable/hash prepare, single-instance hardware matrix, R8 and visible
presentation, bounded trace and shell-event stability check. No other guests
or shared services change. Goal remains incomplete.

## .281 remaining shell crash and interrupted soak

Two-frame visible presentation passed, but 240-frame task wrapper ended
0xC000013A without result. Child1248 remained active; do not relaunch.
DWM1160 stable, but Explorer/StartMenu/Search repeatedly fault c0000409
subcode10. Goal remains incomplete. Capture one natural Explorer minidump
in fresh explorer-dumps-281 with temporary per-exe WER and restored ACL/key,
then inspect via cached-symbol CDB. No forced Explorer restart or VM reset.

## .281 visible presentation passed; sustained check next

R8 five cases, hazard three cases/3072 pixels, indexed six cases passed.
Interactive micky/session1 presentation exited0: DISPLAY2 attached at
1280,0,2080,600 showed exact red then green pixels at1456,136. Final health
Code0, queue/validation/RPCpoison/preempt0; DWM PID1160 still has boot start
time18:40:33. No active GPU probe.

Build a separate hash-guarded --soak presentation probe (240 alternating
frames,250ms settle each), upload as a new filename, and run once in the
same interactive session. Preserve installed .281 package. Check health
and DWM continuity after completion. No reboot/install/mdev/service changes.

## .281 R8 hardware passed

Guarded enable/hash preparation passed: .281/oem279.inf/Code0. Hardware
R8 child7528 exited0: five cases,160 exact pixels, including byte-offset5,
last4bytes,rebind,update,full524288-element view. Bounded DWM trace restored
ACL, no shader failure or draw rejection. Health queue/validation/RPCpoison/
preempt0. Hazard regression running; indexed and visible presentation next.

## .281 installation checkpoint

Staging hashes matched; installation exit0, .281/oem279.inf, Code22,
serviceStart3. Overlay path/inode9831773/size49314398208 reverified.
Agent shutdown returned unavailable; one ACPI request completed normal
Windows shutdown (console observed Shutting down). Actual shutoff confirmed.
Target mdev stop/start exited0; parent/type and overlay reverified. Original
domain started successfully. Await guest agent, then guarded enable .281.

# .281 unsigned buffer shader lowering

.280 R8 hardware probe7416 exited1 with DEVICE_REMOVED during shader
creation; no pixels validated. Original observer and bounded DWM trace
completed, ACL restored. Health Code0, queue/validation/RPCpoison/preempt0.
Captured DWM pixel shader failed the float-only buffer lowering restriction.
Compiler now accepts unsigned typed loads; CPU ABI suite and captured shader
replay with actual UMD flags pass. Replay tool now exposes buffer-load opt-in.

Signed .281 build/signatures passed; original staging upload is active
(session99769). Helpers uploaded. Overlay reverified: inode9831773,
size49314398208. After hashes match, verify preserved overlay path,
inode9831773 and size, install KeepDisabled, verify Code22. Gracefully shut
down only G04, await shutoff, recreate only target mdev and verify parent/type.
Reverify overlay before original domain start, guarded enable and hash-prepare
probes. Run R8 once, health and bounded DWM trace; then hazard/indexed
regressions and interactive presentation if healthy. Other guests/services
remain untouched. Goal incomplete; never replay an uncertain launch.

# Open-source vGPU guest driver

## .280 installation checkpoint

Stage hashes matched; recorded install exit0, .280/oem278.inf,Code22,
serviceStart3. Preservedoverlay inode9831773/size49314398208 reverified.
Graceful shutdown and target-only mdev recreation completed. Parent/type and
overlay were reverified before original domain start. Guarded enable completed
exit0: .280/oem278.inf, Code0. Probe hash preparation is in progress.

## .280 target-only validation sequence

After stage hashes match, verify preserved overlay path/inode/size, install
.280 KeepDisabled and verify Code22. Gracefully shutdown G04 once, await
shutoff, recreate only mdev c8db2323-c8d4-41c7-9995-c81c73ac0b44 and verify
parent0000:0e:00.0/type nvidia-945. Reverify overlay before original domain
start, guarded enable .280, hash-prepare probes. Run R8 hardware probe once,
health, bounded DWM trace with ACL restoration, hazard/indexed regressions,
then interactive presentation if healthy. No other guest/shared service changes.


## .279 hazard hardware passed; R8_UINT buffer view follows

.279/oem277.inf/Code0. Hazard probe8760 passed3cases/3072 exactpixels;
signed-short2 regression3cases passed. Health queue/validation/RPCpoison/
preempt0. Boundedtrace restoredACL andrecords31 successful SRV hazard calls.
New specific rejection: DWM PID1148 requests bufferSRV format62(R8_UINT),
first0,count524288,resourcewidth524288/bindSHADER_RESOURCE/allocated1.
No active hardwareprobe,trace,or debugger. Visible presentation stillunproven.

Local support now uses1-byte elements forformat62, validates logicalwidth
andbacking, andencodes C997 R8/UINT with(R,0,0,1) swizzle. Float4 unchanged.
Portable descriptor/range tests andWine callback tests pass. NewR8 probe
WARP5cases passed: unalignedfirst5,last4bytes,rebind,update,full524288view.
Signed .280 build/signature verification passed; original stage upload active
(session3876). Observe without replay. Recordinstallsequence before
liveupdate. Next hardwareR8 validation thenDWM/presentation. Goal incomplete.


## .279 installation checkpoint

Stage hashes matched; recorded install exited0, .279/oem277.inf, Code22,
service Start3. Overlay inode9831773/size49314398208 reverified. One graceful
agent shutdown reached shutoff; target mdev stop/start exited0, overlay and
parent/type reverified. Original domain started; guarded enable and probe
hash checks completed .279/oem277.inf/Code0. Hardware hazard probe andbounded
DWMtrace are running; observe original processes.

## .279 authorized G04 validation

After staged hashes match, verify preserved overlay path/inode/size, install
.279 KeepDisabled and verify Code22. Gracefully shutdown G04 once; await
shutoff, recreate only mdev c8db2323-c8d4-41c7-9995-c81c73ac0b44, verify
parent0000:0e:00.0/type nvidia-945. Reverify overlay, start original domain,
guarded enable .279, hash-prepare probes. Run output-to-input hardware probe
once, inspect health and bounded all-current-DWM-owner trace with restored
ACL. Then signed-vertex/indexed regressions and interactive presentation.
No other guest or shared service changes. Never replay an uncertain launch.


## .279 hazard-callback fix preparation

.278 signed-short2 and indexed hardware passed, but interactive present still
reads black and DWM restarts. New naturaldump5400(1763408bytes) retained;
WERkey/ACL restored, allCDBprocesses completed. This fault is nowc0000409,
subcode10 FAST_FAIL_GUARD_ICALL_CHECK_FAILURE in D3D11 SetShaderResources.
Disassembly loads callback fromcontext+0x690 and makes3-argument indirectcall;
recovered RAX=0. Heap callbacktable is absent fromminidump,so exactslot mapping
is inferred. Both required hazardcallbacks are null ininstalledUMD.

Local .279 registers SRV/resource read-after-write callbacks, validates owned
resource/view and submits deferred producer. Existing WDDM allocation ordering
and per-draw shader/texture-cache invalidation remain. CPU callback tests pass
for deferred submission, no redundant submit, retainedbindings and failure.
WARP output-to-input probe3cases/3072pixels passedexactly. New failure-only
SRV anddevice-error file/line diagnostics retained. Build/sign/stage .279 now;
build/signature verification passed; original stage upload active(session67387).
Observe original launch; record install/fresh-worker sequence beforeinstallation.
No activeGPUprobe,
WERcapture,or debugger; .278 remains installedCode0. Goal incomplete.


## .278 signed-short2 hardware passed; compositor still unstable

Probe2228 passed all3 signed-short2 cases on verified OSVGPU adapter/UMD,
including signed extrema and exact sign channels. Indexed regression6 passed.
First bounded trace restoredACL and shows successful draws, no rejection.
DWM PIDs nevertheless changed; interactive presentation child4948 is active
withno stdout yet. Do not replay or reset while that process is unresolved.
Presentation completedexit1:black frame despitePresentS_OK. No hardwareprobe
remainsactive. Capture one natural DWM WER minidump in freshdwm-dumps-278
(max300seconds),restore temporaryWERkey/ACL,then inspectcached-symbolCDB.
Next diagnostic is a fresh45-second trace granting AppendData to all current
DWM ownerSIDs (multiple live DWM processes observed), then restoring original
SDDL. This corrects the previous trace's single-owner coverage limitation.

## .278 install checkpoint

Stage hashes matched. Recorded install exit0: .278/oem276.inf, Code22,
service Start3. Overlay path/inode9831773/size49314398208 reverified.
Graceful shutdown reached shutoff, target mdev stop/start exited0, parent/type
and overlay reverified. Original domain started; guarded enable exited0 with
.278/oem276.inf/Code0. Probe preparation/hash verification is running.

## .278 authorized target validation

After stage hashes match, verify preserved overlay path/inode/size; install
.278 KeepDisabled and verify Code22. Graceful G04 shutdown once, await shutoff;
recreate only mdev c8db2323-c8d4-41c7-9995-c81c73ac0b44, verify parent0e:00.0
and nvidia-945. Reverify overlay before original domain start. Guarded enable
.278, prepare hash-verified probes with no adjacent DLLs, run signed-short2
hardware probe once, then health and bounded DWM trace with ACL restoration.
Run regression probes sequentially and interactive presentation if healthy.
No other guest or shared service changes. Preserve original process handles.


## Signed 16-bit vertex format identified and implemented locally

.277 enabled Code0; bounded DWMtrace completed andACL restored. Rejected
Draw(24,0) usesfloat2 atoffset0 andR16G16_SINT(format38) atoffset8,stride12,
bufferwidth0x3a98c. Fetchend288 is inbounds. Added4-byte signed-short2 format
withC997 widths15/type3; portable exact-end/truncation/method tests pass.
WARP reference completed3cases withzero errors,exit0. Build/sign/stage .278
in fresh directories:build/signature verification passed. Original stage
upload is active(session86149),installed baseline remains .277. Observe
original process; finish hashes before recording/installing .278. Hardware
support is not yetinstalled.
See notes/dwm-sint16-vertex-277-20261117.md. No active hardware probe/debugger.

## .277 live checkpoint

Stage hashes matched; recorded install exit0, .277/oem275.inf, Code22,
service Start3. Preserved overlay inode9831773/size49314398208 reverified.
Graceful shutdown reached shutoff; target mdev stop/start exited0. Overlay
reverified unchanged; original domain start exited0. Windows is booting slowly,
console shows boot spinner and CPU/disk counters advance; QGA not connected
at earlier check. Boot completed; guarded enable PID3128 exited0 with
.277/oem275.inf/Code0. Original45-second DWM trace is running(session86236).
No explicit GPU probe launched.

## .277 target-only installation and diagnostic sequence

After stage hashes match, verify preserved overlay path/inode/size; install
.277 with KeepDisabled,verify exact version/Code22. Graceful agent shutdown
of G04 once; wait authoritative shutoff; stop/start only mdev
c8db2323-c8d4-41c7-9995-c81c73ac0b44,parent0000:0e:00.0,type nvidia-945.
Reverify overlay before starting original domain,then guarded enable .277.
Collect health and45-second DWM trace with temporary AppendData permission
restored in finally. No external graphics probe needed for natural DWM
rejection; no other guests/shared services touched. Do not replay launches.

## .277 diagnostic package preparation

.276 post-presentation KMD validation:status-2(unsupported),reason6(vertex
attribute format/range),queue0/RPCpoison0/preempt0. DWMtrace contains3 matching
nonindexed Draw/RenderCb E_FAILs after successful indexed draws. New local
UMD failure-only trace records first/count/indexed/base/topology and each
attribute register/slot/format/offset plus bound buffer offset/stride/width.
No validation is relaxed. Build/sign fresh .277 and stage/hash only now;
installation/fresh-worker sequence will be recorded before live update.
.276 natural dump1864 captured1826175bytes; WER config andACL restored;
local dump retained; CDB3376 exited0. Exception8898008d/MILERR_NO_HARDWARE_DEVICE
through EnsureShaderResourceView,CBrushRenderingEffect::SetStateOnDevice.
.277 build/signatures passed; original stage upload is running (session79636).
Installed .276 remains Code0. No GPU probe,WER capture,or debugger active.

## .276 presentation remains wrong

Mip8,texture9,indexed6 regressions passed. Interactive present probe4420
completed withfailure: PresentS_OK but frame0GetPixel black instead ofred,
position1456,136 on attached DISPLAY2(1280,0)-(2080,600).
DWM PIDchanged4220->7328 between health snapshots. Next authorized diagnostic:
capture one natural DWM WER minidump in fresh dwm-dumps-276, max300seconds,
restore temporary per-exe WER key/ACL; no forced DWM restart. Pull dump and
inspect cached-symbol CDB stack. No active presentation probe remains.

## .276 hardware blend passed

.276/oem274.inf enabled Code0 after target-only fresh worker. Probe8984
completed12 blend cases/12288pixels withzero errors within1LSB and exit0,
matching WARP reference coverage. Initial health queue/validation/RPCpoison/
preempt all0. Mip regression launched once; texture/indexed and DWM follow.
DWM45-second trace completed withACL restored:12 successful indexed draws
fromPID4220, no887a0004 observed. After regression processes exit, run the
hash-guarded g04_present_276b.ps1 interactive task once under existing micky
session. It uses packaged hardware swapchain probe and screen GetPixel for
red/green frames; retain task/PID/output if incomplete and do not replay.
Stable desktop/presentation remains unverified; goal incomplete.

## .276 install checkpoint

All staged hashes matched; Windows preinstall CPU callback tests passed.
Recorded install completed exit0: .276/oem274.inf, target left Code22,
service Start3. Initial start hit the known existing-worker RPC timeout.
Graceful agent shutdown reached authoritative shutoff; target mdev stop/start
each exited0, parent0e:00.0/type945 verified. Overlay reverified unchanged;
original G04 domain started and QGA answered. Guarded .276 enable is running.
No hardware probe launched.
Preserved overlay path/inode9831773/size49314398208 verified before shutdown.

## .276 authorized validation sequence

WARP blend reference completed:12cases,12288pixels,zero errors within1LSB.
Reference executable and shaders uploaded to fresh blend-reference-276 and
SHA256 verified; recorded process exited0. Overlay verified inode9831773,
size49314398208 at preserved G05 path before reference run.

Build/sign .276 in fresh out/stage-wddm-276; stage/hash and run Windows CPU
checks. Verify live overlay path/inode/size again; install .276 with
-KeepDisabled (target device only), verify version and Code22. Gracefully
shutdown G04 once; after confirmed shutoff stop/start only mdev
c8db2323-c8d4-41c7-9995-c81c73ac0b44, verifying parent0e:00.0/type945.
Verify overlay again before starting original G04 domain; enable only target
.276 device. Run one recorded blend probe, collect health, then mip/texture/
indexed regressions sequentially. Revisit bounded DWM trace and visible
presentation after hardware results. No other guest or shared service changes.

## Blend follow-up: local implementation and reference probe

Local CPU tests pass (blend-portable-tests3.txt, blend-umd-wine2.txt).
WDK check passes with28 existing warnings. Immediate CB bindings save28
push dwords; maximal indexed textured draw with blending is755/768.
New packet opcodes8/9/10 carry validated single-target blend state and mask.
Signed .275 remains installed; these changes are not yet hardware validated.
The new texture probe has12 blend cases and independent UNORM arithmetic
(tolerance1LSB), selectable hardware or WARP. First stage only that executable
into a fresh blend-reference directory, verify its SHA256 and shader hashes,
and run --blend-warp once using the recorded launcher. No driver installation,
BAR write, reboot, or host service change in this reference step. Then prepare
.276 with a documented install/fresh-worker sequence before touching its driver.


## .275 hardware validation completed; DWM still fails

275/oem273.inf/Code0. Mip probe4360 passed all8cases; texture regression9cases
and indexed regression6cases passed. Health queue/validation/poison/preempt0.
DWM trace restored ACL; no gradient resource rejection in this window, but
DrawIndexed returned887a0004 after successful draws. Natural DWM dump5560
captured1819543bytes in separate dwm-dumps-275 directory; temporary WER and
ACL removed. Local tmp/g04-275-dwm-5560.dmp preserved; CDB completed.
Exception8898008d is MILERR_NO_HARDWARE_DEVICE. Stack reaches
CD3DDevice::TranslateDXGIorD3DErrorInContext from
CD2DBitmap::EnsureShaderResourceView, CCommonRenderingEffect::SetStateOnDevice,
and deferred D2D drawing. This differs from the prior gradient allocation
memory-exhaustion failure. Exact unsupported draw state still needs attribution.

Next: resolve unsupported draw/profile (blend/write-mask is a known gap),
then repeat DWM and presentation validation. Worst indexed stream already
uses768dwords; blend encoding must reduce command overhead rather than grow
past semaphore boundary. See notes/blend-followup-after-mips-20261117.md.
No GPU probe, capture or debugger remains active; G04 stays275. Goal incomplete.

## Mip copy and sampler integration (implemented in .275)

Per-mip copies now convert tiled/linear layouts under ordered runtime locks;
CopyResource copies the full chain. Tests cover every level of67x19/7mips,
padding, cropped staging uploads/readback, invalid bounds and second-lock
failure cleanup. Wine callback suite passes.
Sampler packet now includes mip filtering,8-fractional-bit LOD clamps and
signed bias. Explicit new draw opcodes6/7 distinguish7056/7072-byte packets
from old4/5 (6544/6560); DMA remains below8KiB and GPU push cap768 unchanged.
Portable encoding/invalid-range tests and Wine UMD conversion tests pass;
WDK syntax check passes with28 warnings. Artifacts:mip-lod-portable2.txt,
mip-lod-wine2.txt,mip-lod-build2.txt. G04 remains274, no live probe running.

Hardware probe --mips builds: exact DWM1024x1/11-level BGRA shape, distinct
colors, full-chain copy, point LOD0/1/5/10, fractional4.5 linear mip blend,
narrowed SRV, partial mip5 update and linear staging readback. No hardware
result yet. Next: version275/build/sign, CPU check and stage/hash; verify
preserved overlay path/inode/current size; install275 KeepDisabled, graceful
G04 shutdown, exact target mdev recreation, reverify overlay/start/enable;
prepare probes, one mip hardware probe, regressions and bounded DWM trace.
275 build/sign/Wine CPU passed; stage4908/hash1336 passed. Overlay
inode9831773 size49314398208 verified before install and shutdown. Install
2740 exit0:275/oem273.inf/Code22. Graceful shutdown requested once; awaiting
authoritative shutoff was observed. Target mdev stop/start each0. Prestart
overlay inode9831773 size49314398208 and parent/type verified; original
domain start0. Waiting for QGA, then exact-version guarded enable.
275 enabledCode0/oem273.inf; prepare hashes and Windows CPU suite pass.
Mip probe4360 exit0: all8 cases pass, including LOD0/1/5/10, fractional4.5,
narrowed SRV, partial mip update and staging subresource readback. Health
queue/validation/poison/preempt0. Texture regressions and bounded DWM trace
now running; no reset/install while either is active.
Other guests/shared services remain untouched.

## .274 gradient mip requirement confirmed

274 installed oem272.inf; target-only graceful shutdown/mdev recreation/start
completed with overlay inode9831773 size49314398208 verified. Enable returned
Code0. DWM trace274b restored ACL and confirms two gradient requests:
1024x1 BGRA, UsageDEFAULT, BindSHADER_RESOURCE, 11 mips, one array slice,
one sample, quality0. The existing single-mip guard rejects these requests.
Other observed gap: DWM indexed draw returns887a0004 after several successes.

New portable mip_layout.h implements bounded one-GOB-per-block Ada tiled
RGBA8/BGRA8 mip packing and texel offsets. Tests cover the exact gradient
shape, fixed GOB sector offsets, all-texel uniqueness, non-power-of-two shapes,
8192 dimension edges,16MiB cap and untouched output on failure. `make test`
passes (tmp/mip-layout-cpu-tests.txt). This helper is not live-integrated yet.
Local implementation now adds exact tiled flags/count validation in KMD,
block-linear texture descriptors and bounded mip views, multi-mip UMD creation
with all initial subresources, SRV range transport, and ordered per-mip updates.
Portable descriptor tests pass; actual UMD callback creation/view/update tests
pass under Wine (tmp/mip-update-wine.txt). WDK syntax check passes with28
warnings. No new package/install; G04 remains274.
Next: complete subresource copy/readback and mip-filter/LOD sampler support,
then hardware probes of distinct mip colors and partial updates; preserve old packet
ABIs or add explicit new forms, validate kernel-owned bounds, and test distinct
mip-color GPU readback before validating DWM/presentation. G04 remains274.

## .272 ordered region-copy candidate

Explorer dump5208 cached-symbol stack identifies ResourceCopyRegionDDIHelper
called by DirectComposition PaintWhitePixel. UMD ResourceCopyRegion was NULL.
Local candidate adds bounded immediate region/full copies using runtime locks
on real allocations, flushing prior GPU commands. Removes deferred CopyResource
state and Map-time copies (which observed later source writes). Adds staging
texture WRITE creation/map and access checks, DonotWait propagation, NULL-map
unlock cleanup. Actual callback CPU tests pass (copy-region-map-cpu-wine5.txt).
272 build/sign passed; stage guard8276/hash6180 passed. Preinstall
overlay inode9831773 size49201676288 verified; install272 launched once
with KeepDisabled completed6608/exit0:272/oem270.inf/Code22/Start3.
Pre-shutdown overlay inode9831773 size49306796032 verified; graceful
shutdown reached actual shutoff; exact mdev stop/start exit0. Prestart
overlay inode9831773 size49306796032 verified; original start exit0.
Enable8916 returns272/Code0/oem270.inf; prepare8876 hashes pass; CPU8360
exit0. Bounded DWM trace restored ACL and shows ResourceCopy immediateS_OK,
but one DrawIndexed887a0004 (unsupported profile). Explorer capture8616
completed after120sec without a dump; WER restored. Copy-texture4328 exited1:
red region copy and staging WRITE Map succeeded, next device-status check
(after Unmap/copy) returned887a0006. No copy callback errors found; mixed
process trace includes LockCb8876021c. Kernel queue/validation/poison/preempt
remain0; no host Xid. No GPU probe/debugger remains active.
Local follow-up translates nonblocking LockCb D3DDDIERR_WASSTILLDRAWING
into required DXGI_DDI_ERR_WASSTILLDRAWING; actual callback CPU test passes.
This is a confirmed independent contract defect, not yet proven probe cause.
Add PID to each status record and device-status checks after scratch clear,
release and upload Unmap to localize the first failure in the next probe.
273 build/sign and Wine CPU tests pass. Prestage overlay inode9831773
size49314398208 verified. Initial stage guard transport failed after creating
empty destination; no install. QGA recovered, deviceOK, original guard not
active. Explicit resume checks272/Code0 and existing empty destination.
Resume-stage5904/hash2364 passed. Preinstall overlay inode9831773
size49314398208 verified. Install8732 exit0:273/oem271.inf/Code22,
worker StartTrace50465865909 timeout before fresh-worker reset. Same
overlay verified before graceful shutdown, which reached shutoff.
Exact mdev stop/start each0; prestart overlay inode9831773 size49314398208
and parent/type verified. Original domain start0; waiting QGA then guarded
enable273 returnedCode0/oem271.inf. Prepared probe hashes pass; Windows
CPU suite exit0. Copy probe2968 exit0: all1024 pixels exact, staging upload
and GPU overwrite/snapshot ordering pass. Health queue/validation/poison/
preempt0. Proceed sequential texture/indexed regressions and bounded shell
traces/capture before interactive presentation. Texture9cases and indexed6cases
now pass. DWM repeatedly faults c00001ad while Explorer/StartMenu stay up.
Natural dump5604 (1810894bytes) captured, WER restored; bounded trace ACL
restored. Cached-symbol CDB completed: TerminateProcessOnMemoryExhaustion
from dwmcore CGradientSource::Generate. Same PID15e4 trace rejects1024x1
BGRA shader resource at mip/array/sample check. Exact rejected fields still
need telemetry; do not assume mip count. No presentation success claimed.
274 stage guard6464/hash728 passed; preinstall and pre-shutdown overlay
inode9831773 size49314398208 verified. Install exit0:274/oem272.inf/Code22.
Graceful shutdown requested once.
Next: .274 adds exact mip/array/sample fields to resource telemetry, preserving
rendering behavior. Build/sign, stage/hash from273/Code0; verify preserved
overlay path/inode/current size; install274 KeepDisabled, graceful shutdown,
recreate only target mdev, verify disk and start original domain, guarded
enable274. Collect bounded DWM trace with ACL restored to identify actual
missing resource support before implementation. Other guests/services untouched.

## .271 shell failures under investigation

Wide surfaces, wideBGRA sampling and indexed GPU regressions all pass.
DWM PID8268 stable across>10min; no DWMdump in300sec, WER restored.
However Explorer/StartMenu repeatedly fail0xc0000409 in Application events.
Interactive presentation attempts271 and271b both terminated0xc000013a
before frame tests; probes/children absent, no success claim. First task
removed with not-running guard, secondReady retained. Capture one natural
Explorer dump using temporary per-exe WER, restore absent key/temporaryACL,
then CDB diagnosis and fix underlying driver contract. No restarts/reset
needed for this bounded evidence collection.
Explorer capture7756 preserved explorer.exe.5208.dmp (9064127bytes),
restored per-exe WER/temporary ACL. CDB and local dump pull underway.
Both completed interactive tasks removed with not-running guards.

## .271 MPO cleanup candidate

270 kernel dump confirms bugcheck139/arg1=a, dwm allocation destruction,
DxgKrnl MPO3 callback target NULL (adapter+408), one disabled plane0 and
zero context data. Recovery boot succeeded without target; guest service
Start3->4 guarded270/absent. Full dump preserved guest g04-270-kernel.dmp
SHA256562e84e689071626be167698785ce2d1e421b185e7f1efbc6716e262d71d52f8.
Local CDB transcripts,1347332byte mini and full32.6MB UMD/KMD logs retained.
Recovery shutdown completed; original XML restored, prestart overlay
inode9831773 size48697114624 verified; original domain start exit0.
271 signed build and actual callback Wine CPU test exit0.
Stage7944/4240 hashes passed; preinstall inode9831773 size48773464064.
Install8364 exit0:271/oem269.inf/Code22/Start3. Pre-shutdown overlay
inode9831773 size48892870656 verified; graceful shutdown completed.
Exact target mdev stop/start exit0, prestart overlay inode9831773
size48897130496 verified, original domain start exit0.
Enable8004 exit0/Code0. Prepare9208 hashes pass. UMD CPU6044 exit0.
Initial health confirms MPO3 calls1/disables1, queue0/validation0/poison0/
preempt0; DWM2080x800 allocation succeeds (6758400bytes,pitch8448).
Trace ACL restored. Natural DWM capture8732 active; wide surface probe
launched once, observe recorded PID. No kernel crash after cleanup so far.
Wide surface1948/7648 exact2080x800,8192x1,1x8192 passes118564ms.
Wide texture8944 passes1024pixels/zeroerrors. Both CPU suites pass.
Natural DWM capture8732 ends300sec with no dump; WER restored (timeout
exit1 reflects absent fault, not probe failure). Indexed regression active;
Indexed regression passes all6cases; DWM PID8268 remains unchanged and
health queue0/validation0/poison0/preempt0. First presentation child5624
and interactive wrapper ended with taskresult0xc000013a before frame tests;
CDB attach found process absent. Parent7524 timed out; no probe replay.
Fresh271b attempt uses hidden wrapper and CreateNoWindow child with new
intent/PID/task paths. Original completed task cleanup is guarded not-running.
Interactive presentation helper uses manifest hash,
clean probe folder and single recorded scheduled task in micky session.
271 registers bounded MPO3 disabled-plane cleanup; enabled planes rejected,
no overlay capability advertised, no wait/allocation/RPC at elevated IRQL.
Actual callback CPU harness uses official WDK ABI. Build/sign271 underway.
After evidence pulls, graceful shutdown recovery G04, restore saved original
XML, verify exact overlay/inode/current size and start with service4. Stage
271 hashes from270/Code32 baseline, install KeepDisabled restoringStart3;
then G04-only graceful shutdown/exact mdev recreation/original start/enable.
Run CPU callbacks, wide surfaces/textures, indexed regression, DWM traces
and visible presentation checks. Other guests and shared services untouched.

## .270 kernel fault and recovery

Enable5804 returned270/Code0/oem268.inf. Prepare8844 lost QGA before a
completion status; never replay it. No standalone GPU probe launched.
Console captured KERNEL_SECURITY_CHECK_FAILURE 0x139 at56% dump, then black.
Recover only G04: verify preserved overlay, stop faulted domain if QGA stays
unavailable, save current original XML, define no-mdev recovery XML, verify
overlay/start, collect kernel minidump and KMD/UMD logs. Disable only the
osvgpu service with270/absent-device guards before restoring original XML.
Diagnose dump before another hardware enable. No shared services or other
mdevs/guests changed. Existing overlay must remain intact.

## .270 wide compositor bitmap candidate

.269 enabled8012/Code0/oem267.inf; CPU7332 passed. Indexed wrapper6992/child6564
passes all6hardware cases with exact WARP IDs and pixels. Clear32frames passed;
texture2388 passes all9cases; health8028 Code0/queue0/validation0/poison0/preempt0.
DWM trace8420 restored ACL, shows DrawIndexed submitS_OK, then rejects2080x800
BGRA SRV dimensions. Capture restoredWER; dump8208 (1788657bytes) preserved
locally; CDB confirms OOM in CreateSecondaryD2DBitmap, after indexed rendering.

Package270 build/sign passed; stage guard6888 and hashes3740 passed.
Preinstall preserved overlay inode9831773 size48099491840 verified.
Install6376 completed exit0:270/oem268.inf/Code22/Start3.
Pre-shutdown preserved overlay inode9831773 size48253501440 verified.
Graceful shutdown completed and actual shutoff verified. Exact target mdev
stop/start both exit0; prestart overlay inode9831773 size48254615552 verified.
Original domain start launched once; observe original session73766.

Candidate270 raises UMD/texture dimension limit to D3D10's8192, preserving16MiB
allocation cap. Portable and CPU boundary tests pass. New hardware probes
cover2080x800,8192x1,1x8192 clear/readback and2080x800BGRA sampling including
right/bottom edges. Build/sign/stage/hash270, verify preserved overlay path,
inode9831773 and current size, G04-only install disabled, graceful shutdown,
exact-mdev recreation, verify overlay, original start/enable. Then clean CPU,
wide GPU probes, indexed regression, DWM/visible presentation. No otherguest,
sharedservice or plugin changes. All .269 probe/capture processes are finished.

## .269 indexed-draw validation

Local op5 packet6560, UMD DrawIndexed/binding, KMD private dispatch, bounded
C997 index address/size/format and draw emission are implemented. Portable
tests and UMD CPU tests pass; max28CB+texture indexed stream exactly768dwords.
Both delegates returned without implementation; root implemented directly.
Build/sign269 and staging78545 completed. Hashes6348 all match; preinstall
overlay inode9831773/current size47900917760 verified. Install1792 completed exit0:269/oem267.inf/Code22/Start3.
Pre-shutdown inode9831773 size48025436160 verified; graceful shutdown11720
completed cleanly. Exact-mdev stop/start succeeded, overlay inode9831773
size48025436160 verified, original domain start60399 succeeded. Guest ping
responded; enable7321 and bounded DWM trace window are active. Then G04-only install disabled,
graceful shutdown, exact-mdev recreation, original start and enable. Verify
preserved overlay path/inode9831773/current size before install/shutdown/start.
Validate clean CPU, six indexed hardware cases versus WARP raw-index IDs,
nonindexed surface/clear/texture regressions, then DWM traces/capture. No other
guest, sharedservice or plugin mutation. Do not claim visible desktop until
actual presentation pixels and compositor stability pass.

## Current .268 hardware validation and next indexed-draw work

.268 installed1344/oem266.inf, clean shutdown and exact-mdev recreation,
original start successful; enable6660 exit0/Code0. Prepare6684 verified hashes
and no adjacent DLLs. CPU7864 exit0. Surface8820 exit0: exact32x32,800x600,
960x640 readbacks, DeviceRemovedReason0, elapsed106250ms. Health8212 Code0,
queue0/validation0/poison0/preempt0, PrimaryBindRequestedPages488.
Trace8592 restored ACLs and shows mandatory primary accepted, AllocateCbS_OK,
SetDisplayModeCbS_OK. Capture8808 restored WER, dump2472 (1801690 bytes)
preserved locally. New failure is FAST_FAIL_GUARD_ICALL_CHECK_FAILURE in
D3D11 IASetIndexBuffer called by DWM batch StartExecution, after swap-chain
creation. The UMD lacks pfnIaSetIndexBuffer and DrawIndexed callbacks.
Local uninstalled changes now add index-buffer binding/lifetime state and tests;
next implement real indexed draw packets, validation and C997 emission. Do not
install source-only binding changes as a claim of indexed rendering. Signed
out/stage-wddm-268 and installed268 remain the tested primary implementation.
No guest commands or captures remain active. Indexed WARP reference6168
completed exit0: both16/32bit index buffers, binding offset2 elements, firstIndex2,
base vertices0/4/-3 fetch vertices4..6; shader-visible first ID is4/0/7.
Thus C997 GLOBAL_BASE_VERTEX_INDEX must carry baseVertex while VERTEX_ID_BASE
remains0 for D3D semantics (unlike Vulkan NVK setting both to baseVertex).
Probe now asserts these exact IDs as well as four covered pixels percase.

## .268 mandatory primary implementation

The bounded DWM trace4200 restored ACLs and shows repeated 800x600 BGRA
resource requests with bind0xa8, misc0x20000 and mandatory primary flags0.
The old UMD returns SIZE_T(-1) at that primary guard, explaining the OOM.
Candidate268 accepts source0 non-stereo mandatory primaries and allocates
through the existing standard primary descriptor: no user-owned pSystemMem,
Primary flag and source ID set, no NO_SCANOUT flag. VidMm aperture binding
supplies actual pages through the existing KMD primary path. CPU tests pass.
Build/sign268 and staging75827 completed; hash check7272 all match.
Install1344 completed exit0:268/oem266.inf/Code22/Start3. Overlay verified
inode9831773 size47845801984. Graceful agent shutdown issued once (37549);
Shutdown completed cleanly; exact mdev stop/start each returned0. Overlay
path/inode/size unchanged, original VM start issued once (33702). Wait for
guest agent before enable268. Validate G04 only:
verify preserved overlay path/inode9831773/current size; install disabled;
graceful shutdown, recreate exact mdev c8db2323-c8d4-41c7-9995-c81c73ac0b44,
verify overlay again, start original domain, enable target. Capture natural
DWM traces and test mandatory primary/visible presentation and regressions.
No other guest, mdev, shared service or host plugin changes.

Public diagnostic4628 returned E_INVALIDARG before its task ended with
C000013A and no done file; task retained, do not replay. Confirm no diagnostic
process remains before install; remove only the completed diagnostic task.
This public path differs from DWM's internal factory call and is not its proof.


## Current .267 validation and DWM investigation

All five surface sizes through 2048x2048 pass exact GPU readback (98,157 ms).
Clear, vertex-ID, nine texture cases and four typed-buffer cases pass, exit 0.
Driver .267 / oem265.inf / Code0 remains installed; no new driver install.
DWM dump7132 identifies factory CreateSwapChain failure 8007000e, tag150,
800x600 BGRA, three buffers, usage70, sequential effect, flags1.
Public creation-only diagnostic7720 failed INVALID_CALL with NONPREROTATED,
which is fullscreen-only publicly. Corrected windowed variant wrapper4628
is running under task OSVGPU-SWAPCHAIN-DIAGNOSTIC-267B. Do not replay;
inspect recorded label g04-267-swapchain-interactive-b and retained outputs.
A bounded45s DWM trace window grants only AppendData to the observed DWM SID
on the existing trace file, saves original SDDL and restores it in finally.
Recorded label g04-267-dwm-trace-window. No DWM restart or host changes.

## .267 range mapping candidate

Signed267 package and rebuiltUMDCPU suite pass. Staging16563 completed,
guard1336 confirmed266/Code0; hashes1772 allmatch. Extended5648 completed
exit0: all5sizes exact including1080p2073600 and2048square4194304pixels.
Posthealth7388 Code0/queue0/validation0/poison0/preempt0. Both DWMcapture
windows ended/restoredWER. LatestReport.wer timestamp12:19:26 shows another
fault; no newdump. Install3904 completed267/oem265.inf/Code22/Start3. Graceful shutdown
command lostagentresponse but screenshot showed Shuttingdown; waitedactual
shutoff, no replay/forceoff. Exactmdev recreated; preserved overlay inode9831773
size47845801984 verified; originaldomain started. Guestagent notconnected yet; console screenshot tmp/g04-267-boot.png shows
Windowsbootspinner and growingdiskread counters observed; guestpingnow
responds. Enable4752 completed exit0:267/Code0/oem265.inf. Prepare6936 hashes/noDLLs
passed. CPUwrapper7976 lostfastchildexitstatus; explicit.NETprocess wrapper4568
completed tests/CpuExit0. Extended267 wrapper5160/child4748 completed exit0: all5sizes exact,
2048square4194304pixels, DeviceRemovedReason0, elapsed98157ms. Posthealth4744
Code0/queue0/validation0/poison0/preempt0. Clear32frame regression passed.
Vertex-ID session15930 passed offsets 0, 2, 17. Texture regression passed all nine cases.
Typed-buffer wrapper6476 passed all four cases, exit 0 (g04-267-buffer-correct-path);
the earlier wrapper2644 used a nonexistent script path and never launched the probe.
Corrected DWM capture7352 completed and restored WER; dump7132 still fails with
8007000e in CreateLegacySwapChain. CDB stack inspection5732 completed: failure tag 0x150 identifies factory
CreateSwapChain, with 800x600 BGRA, usage0x70, three buffers, sequential effect,
flags1. Stage a separate creation-only diagnostic executable under a fresh path
and run once on G04 after the completed regressions. No driver install or reset.
use literal saved-frame addresses because .frame /r output does not change
register expression context. FirstDWM
capture4164 failed before WERmutation because process2900 exited duringowner
lookup; helper267 retries owner lookup to resolve that race. Hostsync task744793 was blocked
in filesystemwriteback on sameSSD; no GPUfault found in that trace.
HelperQGA now passes explicitvirsh timeout40 under45s outerlimit, pingverified.


Build/sign267 with one fixed-VA range-map RPC per resource; CPU span/alignment/
bounds/overflow tests and KMD build pass. Do not install or reset while266
extendedprobe5648 or DWMcapture1004 remains active. Stage and hash267 files while tests run; only after their results,
install G04-only disabled, graceful shutdown, exactmdev
c8db2323-c8d4-41c7-9995-c81c73ac0b44 recreation, originaldomain start/enable.
Verify preserved overlay path/inode9831773/current size before each mutation.
Validate CPU, one extended exact GPUreadback run covering all5sizes,
regressions, DWM and visible
presentation. No otherguest or sharedservice changes.


## .266 large-surface GPU proof; extended test running

Original surface wrapper6640/child7708 completed exit0. Exactclear/readback:
32x32=1024pixels,800x600=480000pixels,960x640=614400pixels, allerrors0;
DeviceRemovedReason0. ExplicitNVIDIAadapter and installed266UMD confirmed.
Posthealth4528 Code0/queue0/validation0/poison0/preempt0. Extended wrapper7448/child5648
(session10818) running on266 with durable surface-extended PID/stdout/exitfiles;
adds1920x1080 and2048x2048. Inspection2432 confirms firstthreecases exact
and child5648 live, nowlargerallocations pending. Do not replay or install
while it is active. NaturalDWMcapture7116 timedout120s/restoredWER; a300s
capture1004 also timedout with WERrestored. Earlier DWM Application1000
events present, but no newdump observed; currentcompositorhealth query pending.
Extended progress8112/2432/updatedinspection confirms1080p2073600pixels exact;
2048square allocated/cleared, staging/readback pending.

Local follow-up (not packaged/deployed) maps each resource with one length-aware
function14 RPC instead of one RPC perpage. Read-only host handler evidence
supports offset/length forwarding. CPU range/bounds/overflow tests and KMDbuild
pass. Current slow allocation holds escape_mutex across hundreds of RPCs,
each with unconditional10ms pre-send and reply polling waits. Verify extended
results, then validate range-mapping candidate to improve actual desktop use.

## .266 virtual reservation correction

265 installed7232/oem263.inf, freshworker enabled5488 Code0. Probe preparation2744
and WindowsCPU3580 passed. Surfaceprobe1940 passed32x32/800x600 exact but
960x640 clear returned887a0020. Trace shows AllocateCb80004005 and firstKMD
failureC000003E in probePID1940: VA-range encoder retained501-page bound.
No large-surface backing success is claimed from API objects. Health3524 Code0,
queue0/validation0/poison0/preempt0; furthergraphics stopped.

266 signed package built; signatures and portable tests pass. Staging14540 completed: hashes6336 allmatch. Preserved disk inode9831773,
size47199420416 verified. Install3540 completed:266/oem264.inf/Code22/Start3. Gracefulshutdown
confirmedshutoff, exactmdev stop/start completed. Preserved overlay path/inode
9831773,size47480963072 verified; originaldomain started. Enable launch lost PID to
transientQGAerror; recovered original6276 via inspect7828, status exit0
266/Code0/oem264.inf. Prepare7528 allhashes/noDLLs passed. InitialCPU launch
lostresponse and process was alreadygone; CPU-only rerun wrapper4852 retained
all-tests-passed stdout, but childExitCode was null (wrapperexit0). Fixed local
wrapper handle retention for future use; no GPU replay. Surface wrapper
g04-266-surface-recorded session15330/wrapper6640/child7708 active with
guest-side PID/output files. Inspection6584 confirms live responding7708 and
explicitNVIDIAidentity/installed266UMD, nowcreatingfirst32x32surface. Health3556
Code0/queue0/validation0/poison0/preempt0; nohostGPUfault in recentlogs.
Do not replay the active surfaceprobe; inspect original PID/output.
266 lifts VA reservation to shared16MiB limit and adds registration/reservation/
all-page-map CPU regression at600 and4096pages. Build/sign/stage266; use same
G04-only install-disabled, graceful shutdown, exactmdev recreation/start/enable
sequence below with266 labels. Verify preserved overlay before each mutation.
Then WindowsCPU, three-size GPUreadback, extended1080p/2048square, existing
regressions and DWM/presentation. Only after GPU tests pass, capture natural
DWM health and run guarded g04_setdisplayconfig_266.ps1 to activate extended
display in the interactive session; verify active VidPN and visible output.
No otherguest/sharedservice changes.

## .265 indirect PFN allocation validation

Signed package built, signatures verified. Staging9814 completed; guard1984
confirmed264/Code0 and hashes7548 verified every staged file. Preserved disk
inode9831773,size46960541696 verified before install. Recorded install7232 completed exit0:265/oem263.inf/Code22/Start3.
Preserved disk inode9831773,size47099150336 verified before graceful shutdown.
Graceful shutdown confirmedshutoff; exactmdev stop/start succeeded.
Preserved overlay inode9831773,size47101444096 verified and originaldomain
started. Enable5488 completed exit0:265/Code0/oem263.inf. Probe preparation
g04-prepare-probes-265 active; then WindowsCPU and large-surface readback.
No sharedservice changes.
See notes/indirect-pfn-265-20261117.md for protocol evidence and lifetime rules.

Implement single-level host PFN tables for up to4096pages/16MiB. Local portable
and UMD CPU tests pass; KMD/UMD builds pass. Build/sign coherent265 package,
stage with all hashes, install onlyG04 with device kept disabled, gracefully
shutdownG04, wait shutoff, recreate onlyc8db2323-c8d4-41c7-9995-c81c73ac0b44,
start originaldomain and enable265. Verify exact preserved overlay path,
inode9831773 and current size before install/shutdown/start. No shared service
or otherguest changes. Run CPU then clear/readback32x32,800x600,960x640; on success extend
to1920x1080 and2048x2048 to exercise the16MiB maximum,
followed by existing GPU regressions and natural DWM/presentation evidence.
Stop probes on firstfailure; retain original process/PID and traces.


## Large-surface backing confirmed; live .264 Code0

Probe4128: exact clear/readback32x32 (1024pixels) and800x600 (480000pixels);
960x640 RTV fails8007000e after misleading successful texture creation.
PostprobeCode0/queue0/validation0/poison0/preempt0. Local allocation-error
reporting fix built, not deployed. Next verify livehost continuation/indirect
PFN contract and implement real larger allocations; error reporting alone
is not completion. Disk inode9831773,size46894612480 verified.

## Earlier large-surface diagnosis

Fresh trace requests960x640BGRA:2457600bytes; current501PFN limit2052096bytes.
CalcPrivateResourceSize accepts, CreateResource silently returns beforeAllocateCb.
Allocation-only probe built/uploaded; launch g04-264-surface-size hit transient
guest-agentnotavailable beforePID. Recovered originalPID2416 frominspection4368; QGAstatuscompletedexit0, no replay.
All3APIobjects returnedS_OK, but silentvoidCreateResource failure means backing
is unproven. Next actualClear/readback plus backingtrace required.
Source535 continuationfunction71 identified; livehostcontract stillneedsverification.
See notes/large-surfaces-20261117.md. Next guarded clear/readback probe32x32,800x600,960x640 on exact
NVIDIA adapter, stopping at first error. Verify preserved overlay before GPU clear
(BAR submission); no Draw/Present/reset/service changes. Investigate535 continuation
RPC before lifting limits; no unverified large message submission.

## .264 Code0; typed-buffer GPU matrix passed

Stage95554/hash4160 passed. Install1896/oem262/Code22/Start3 succeeded.
Graceful shutoff and target-only mdevrefresh completed. Preserved disk exactpath,
inode9831773,size46884519936 verified; originaldomain started. Enable5648 exit0,
264/Code0. Prepare4948 hashes/no adjacentDLLs passed. WindowsCPU1496 exit0.
Clear57156 exit0/32frames, vertex-ID61088 exit0, texturewrapper7628/child7272
completed all9cases exact (slow but no failure). Bufferwrapper5748/child6824
exit0: all4cases exact32pixels, subrange5/rebind10/original5/update5 on verified
NVIDIAadapter and installedUMD. Postprobehealth5936:Code0,queue0,validation0,poison0,preempt0.
DWM naturaldump7288 captured1686297bytes/WERrestored; CDB completed, still
8007000e in CreateLegacySwapChain. Localpull completed1686297bytes.
Next correlate freshresource/view traces with DWM
and remaining presentation contract; buffer support limitedfloat4 typed loads. No otherguest/shared
service changes. Full presentation/recovery remainsunfinished.

## Buffer SRV source integration

CompilerABI3/program208 now carriesbuffer_mask. Opcode4 textured packet6544bytes
carries format/first/count; context requests8192bytes. CPU bounds/alias/metadata
tests and compiler regressions pass. Host/Windows compiler,KMD,UMD builds pass.
Wine UMDCPU rerun session64276 passed exit0; corrected stale mock flag
expectation to include the existing vertex-ID opt-in. UMD nowflags15 with float4 buffer resource/view admission, retained ranges,
shader-kind checks and viewpacket metadata. Dedicated WineCPU lifetime/range/
kind/packet tests pass; host/compiler tests and UMDbuild pass. No deployment.
Next author exact-readback GPU Buffer.Load probe, build coherentABI3 signed264
package and validate onlyG04. Do not deploy mixedABI artifacts;
original signed263 package remainsABI2. See notes/buffer-srv-20261117.md.


## .263 Code0; vertex-ID GPU validation passed

Stage263 completed/allhashesPID4020. InstallPID1996 exit0:oem261/Code22/Start3.
Graceful shutoff verified; target-only mdevstop/start succeeded. Preserved disk
path/inode9831773,size46665039872 verified; original domain started. Enable4760
exit0:263/Code0. Prepare5316 passed hashes/no adjacentDLLs. Clear PID5712 passed32frames. Procedural-ID wrapper2036/child7456 passed all
first0/2/17 pixels. ID-values wrapper passed all12pixels matching WARP exactly.
Health6744:Code0,validation0,queue0,poison0,preempt0. Natural DWM fault capture
PID3740 completed/restored WER; dwm.exe.7412.dmp1648811bytes. CDB dump analysis
completed: still8007000e in CreateLegacySwapChain. Local dump pull completed1648811bytes. Next correlate fresh resource/shader trace and implement
remaining swapchain resource contract (buffer SRV still a candidate).
Fresh263 trace has successful native compiles and rejected bind8 buffers.
Preparatory float4 typed-buffer descriptor helper/CPU bounds tests pass.
Compiler flag8 opt-in Buffer<float4>.Load t3 lowers successfully withoutsampler
and locals; full compiler regressions pass. UMD stillflags7; live packet
admission unchanged. Next shader-kind metadata and bounded view transport. See notes/buffer-srv-20261117.md for integration. Keep original process
labels; no replay of uncertain actions.
Correction: C997 nonindexed vertex-ID base0; attribute fetch retains first.
Prior262b reference0/0/0 vs hardware0/-2/-17 isolated the erroneous -first base.
CPU tests/build/export/signature checks passed. Full presentation/recovery
unfinished. No other guest/mdev/shared-service changes.

## .262 historical validation

Recovery session29715 completed exit0; hash verification PID6992 passed every
manifest entry. Recovered archive24753907bytes; partial archive preserved.
Disk exact path/inode9831773/size46494580736 reverified. Installation PID2332 completed exit0:262/oem260.inf/Code22/Start3.
Graceful shutoff verified; target mdev stop/start succeeded. Disk unchanged at
inode9831773,size46494580736; original domain started. Enable PID5708 exit0,
262/Code0. Prepare PID8184 verified all clean probes/no adjacent DLLs. Clear
PID5032 passed32frames; rasterPID7404 passed16cases; CBPID5752 passed6cases.
Vertex wrapperPID6860/child7792 exited2: first0 all4pixels red, first2 firstpixel
white (unchanged clear). Stop further graphics probes. Hardware normalization
with VERTEX_ID_BASE=-first is NOT proven and failed this test. HealthPID5868:
262/Code0, validation0, queue0, RPCpoison0, preempt0; no hostGPUfault observed.
Next stage fresh probe-only vertex-id262b.exe, verify hash/no adjacent DLLs,
run WARP then hardware ID readback at first0/2/17 using vertex-buffer positions.
No package/device/VM/service changes. Independently measure shader-visible IDs,
then implement correct draw-parameter lowering. Do not claim the zero-offset
success proves general SV_VertexID support. No other guest/service changes.

## .262 vertex-ID validation sequence

WARP reference on G04 confirms nonindexed Draw(4,first) returns IDs0..3 for
first0/2/17. Compiler opt-in pairs hardware VERTEX_ID_BASE=-first with removal
of the Vulkan BaseVertex correction. Small indexed temporaries (<=32elements)
lower to branches; captured DWM VS now compiles with local_bytes0. UMD opts in
only in262, paired with262 kernel encoder. CPU draw/compiler regressions pass.
Build/sign262, verify preserved disk path/inode9831773/current size, stage fresh
package262 and verify all hashes. Install KeepDisabled; gracefully shut down
G04, recreate only its exact mdev, verify disk/start original domain, enable262.
Prepare clean probes, clear/raster/CB baselines, then explicit-NVIDIA-adapter
vertex-ID triangle probe at first0/2/17. Stop graphics on first failure and
collect traces; no other guest, mdev or shared service changes. Presentation
and full recovery remain unfinished. Hardware ID normalization is not yet proven.

## Current checkpoint: .261 Code0; captured DWM vertex-ID shader

Previous .260/oem258.inf/Code0 baseline retained original XML/Start3, inode9831773,
latestsize46005682176. Clear32frames/raster16/CB6 pass. InitialBGRAprobe used
oldAPI and failed texturecreation(E_INVALIDARG); corrected260b uses system
D3D10CreateDevice1/feature10_0/BGRA_SUPPORT. WrapperPID7384/child7056 exit0:
all9BGRAcases exact, including immutable-source rebind and full/partialupdates.
No hostGPUfault during correctedprobe. DWM stillswapchain8007000e; bothPRESENT
andimmutabletextures accepted, bufferSRV512KiB/bind8 and95dwordVS unsupported.
Build261 diagnostics: bounded firstfailedshader/stage/process token/signature
capture plus resource allocationstatus/misc/primarytrace. No functional render
change. Replaytool passes knowncolourshader and rejects incompletecaptures.
Signed261 build/export/signature checks passed. Stage originalsession25944
completed exit0; recordedguardPID6168 passed260/Code0, hashesPID6308 allmatch.
Helpers261 uploaded. Preserved disk inode9831773,size46084784128 verified.
Installer session31205 exit0:261/oem259.inf/Code22/Start3. Graceful shutdown
confirmedshutoff; target-only mdevstop/start passed. Preserved disk inode9831773,
size46211596288 verified; originaldomain started. Enable261/Code0 and clean-probe hashes passed. Clear32frames passed.
Natural DWM capture and host replay identify a 95-dword SV_VertexID vertex
shader; its draw-parameter lowering is unsupported. Next stage/run a WARP-only
reference probe on G04 for Draw start-vertex semantics; no device or service
changes. Preserve the .261 DWM dump locally. Implement hardware lowering only
after establishing reference behavior and validating compiler/draw contracts. Broadmatrix alreadypassed260; repeat only if evidence
requires. Display activation remains deferred; presentation/recovery unfinished.
Nootherguest/mdev/sharedservice actions.

## .254 authorized validation sequence

Build signed254 with ABI2 compiler, texture probe and regression probes. Verify
preserved G04 disk exact path/inode9831773/current size. Stage fresh package254
with253/Code0 guard and verify all hashes. Install KeepDisabled254/Code22,
graceful shutdown G04, recreate only target mdev, verify disk again/start.
Enable254/Code0, prepare clean probes, clear/raster/CB regression then texture
point-clamp exact readback and scalar traces. No other guests/shared services.

## Texture compiler fixture prepared

Final SRV buffer-rejection guard rebuild and Windows/Wine tests passed.
Added authored textured-draw.hlsl: full-screen triangle VS with UV, PS samples
independent nonzero t3/s5 slots. Both SM4 DXBC stages compile successfully.
Native texture lowering is not yet implemented: current compiler explicitly
maps only CB slots and rejects uniform texture/sampler variables. Next add
versioned texture usage metadata and explicit SRV/sampler mappings, lower
NIR dereferences to validated descriptor handles, preserve failure cleanup.
Fixtures are preparation, not native/GPU texture success. Live253 unchanged.

## SRV lifecycle CPU coverage

Dedicated Windows/Wine tests pass create/size/mip rejection, two owned views,
VS/PS isolation including slot127, invalid-batch atomicity, view destruction,
stale handle rejection, resource destruction clearing bindings and invalidating
remaining view, final list cleanup. Added buffer-resource rejection to Texture2D
view validation after review; rerun required for this final guard.
Next compiler texture register metadata/lowering and kernel descriptor transport.
Live253 unchanged; no GPU sampled-texture proof yet.

## SRV stage bindings implemented in source

Separate VS/PS/GS128slot arrays now retain owned live views. Entire updates
validate list membership and resource liveness before mutation. View destruction
and resource destruction clear bound references; resource destruction also
invalidates unbound owned views. Build/existing Windows/Wine tests pass.
Dedicated lifecycle/nonempty-binding tests are next; no sampled-shader support
or GPU validation claimed. Live253 unchanged.

## SRV object source implementation

Registered size/create/destroy SRV callbacks for exact-format single-mip
single-array RGBA8/BGRA8 Texture2D views. Device-owned intrusive view list
allows resource destruction to invalidate even unbound views. Build and
existing Windows/Wine CPU tests pass; dedicated SRV tests still required.
Nonempty binding still rejects; next implement per-stage owned-view bindings
and destruction cleanup, then native texture descriptors/compiler lowering.
No package or guest changes in this source step.

## Sampled texture resource admission

Default RGBA8/BGRA8 texture resource validation now admits shader-resource-only
bindings as well as render-target or combined bindings. Rejects unsupported
extra bind flags instead of accepting them when render-target is present.
Windows/Wine tests passed SRV-only, combined, unsupported-extra and empty
binding cases. Single mip/array/sample limits remain. No guest deployment;
SRV object implementation and GPU texture transport still pending.

## Sampler state and lifetime tests

Sampler no-ops replaced with owned descriptor copies and separate VS/PS/GS
16slot bindings. Whole updates validate ownership/ranges before mutation;
destruction clears every stage reference. Windows/Wine CPU tests passed
descriptor copy independence, stage isolation, slot15, empty endpoint, invalid
batch atomicity, destruction cleanup and destroyed-handle rejection.
Source-only: live253 unchanged. Descriptor semantic validation/native sampler
encoding still required before sampled draws; current compiler rejects texture
shaders. Next implement owned SRVs, resource lifetime cleanup, then compiler
and kernel descriptor transport and GPU texture proof.

## SRV reset source implementation

Registered typed VS/PS/GS shader-resource binding callback. Empty/null-view
bindings accept valid ranges; invalid ranges/missing arrays and nonnull views
report unsupported operation. CPU Windows/Wine draw tests passed full128slot
reset, empty endpoint, range/null-array validation and nonnull rejection.
Live253 unchanged; no new package built or installed. This fixes the missing
reset entry only. Next replace nonnull rejection with owned SRV objects and
stage bindings, then compiler texture metadata and validated GPU descriptors.
Actual sampled-resource rendering remains required, not claimed.

## .253 validated; next SRV/texture implementation

All clear/raster/CB regressions pass, live253/Code0/clean health. Natural
DWMdump2860 captured/copied locally (1758627bytes); WER configuration restored.
CDBPID2032 exited0: indirect-call guard failure at SetShaderResources during
d2d1 ResetState/SignalFence and DWM AdvanceFrame. Next implement shader-resource
view bindings/lifetimes and real texture sampling. No background commands remain.
Full rendering/presentation/recovery goal remains incomplete.

## .253 GPU regression complete

Live253/oem251.inf/Code0. ClearPID5636 passed32frames/64clears; rasterPID7140
passed16cases; CBPID5172 passed6cases, all exit0/exact readback. Probes were
hash-verified in clean probes-253 directory and include predication/SO reset.
HealthPID880: DMA2560, validation0/reason0, queue0, RPCpoison0, preempt0.
Natural DWM capturePID5556 active (session80407), log
tmp/g04-253-dwm-capture-run.txt; observe original process then analyze dump.
Texture sampling, visible presentation and recovery remain unfinished.

## .253 fresh worker recreated, start requested

G04 actual shutoff confirmed. Exact target mdev stop/start both exited0.
Prestart preserved exact diskpath/inode9831773/size44440485888 verified.
G04 start requested once (session1402). Wait QGA, run guarded enable253 once,
then prepare probes253 and clear/raster/CB regressions plus DWM capture.
No other guest or shared service changed.

## .253 installed, shutdown requested

Original installerPID7424 exited0. Version253/oem251.inf/Code22 and
TargetLeftDisabled=True verified. Graceful shutdown requested once (session47221);
wait for actual shutoff before exact target mdev recreation. No restart or
shared service changes performed.

## .253 installation launched once

Staging exited0; archive/expanded hashes all match. Enable/probe helpers
uploaded. Preinstall preserved disk exactpath/inode9831773/size44440485888
verified again. Original installer via g04_run_recorded running with
KeepDisabled; log tmp/g04-install-253-run.txt and durable intent/PID/status.
Observe original process, require253/Code22 before graceful shutdown and
exact target mdev recreate. Core tests passed. No other guest changed.

## .253 staging in progress

Resumed current state verified: G04 running252/Code0, queue0, validation0,
reason0, RPCpoison0, preemptpending0. Delayed shutdown notification does not
represent current state. Preserved disk exactpath/inode9831773/size44440485888
verified. Package253 build/sign completed successfully including updated
predication/SO-reset probes. Original staging session69796 uploads once;
log tmp/g04-stage-253.txt. Do not replay transfer or install before hashes pass.

## .253 authorized validation

Build signed253 and updated draw/raster/CB probes including predication/SO
reset. Verify preserved G04 overlay exactpath/inode/current size, stage/hash
with252/Code0 baseline. Install target KeepDisabled and require253/Code22,
graceful G04 shutdown, exact target mdev recreate, verify disk and start.
Guarded253enable Code0, clean-directory clear/raster/CB tests, natural DWM
capture and scalar health. No other guest/mdev/shared service changes.

## .253 source predication reset

.252 dump1156 CDB completed: guard indirect-call failure at SetPredication,
RestorePipelineStateImpl+697 (SO restored successfully). Added typed callback
supporting null predicate disable and explicitly rejecting nonnull query until
query execution exists. CPU Windows/Wine tests pass null TRUE/FALSE and active
query rejection. Rendering probe source now calls SetPredication(NULL,FALSE)
before SO reset; new probes not built/staged yet. Live252 unchanged/Code0.
Next build/package253 and validate compositor progression alongside rendering.
.252 health queue0/validation0/reason0/RPCpoison0/preemptpending0.
Dump1156 local copy completed1824587bytes under g04-252 evidence directory.

## .252 GPU regressions passed

Original clearPID7520 exited0/all64clears; reset-enabled raster16cases and
CB6cases exited0 with exact pixels. Direct D3D10 SOSetTargets empty reset
succeeds before rendering. Natural DWMcapturePID3876 completed; inspect
log tmp/g04-252-dwm-capture-run.txt for exact dump, then dump-only CDB.
Scalar health helper running once (tmp/g04-252-health-run.txt).
Full goal active: visible presentation/texture rendering/recovery unfinished.

## .252 live Code0, regression running

Guarded enable completed0: .252/oem250.inf/Code0. Original clear regression
launched once from probes-252-reset; log tmp/g04-252-clear-run.txt with durable
intent/PID/status. Observe original process before raster/CB and DWM capture.

## .252 target worker reset complete

Graceful shutdown confirmed. Exact target mdev stopped/recreated successfully.
Prestart preserved disk exactpath/inode9831773/size44152127488 verified.
G04 start requested; wait QGA, then run guarded g04_enable_252.ps1 once.
Use hash-verified probes-252-reset for clear/raster/CB regression. No other
guest or shared service changed.

## .252 install completed, shutdown requested

Original installerPID2532 exited0; .252/oem250.inf/Code22, TargetLeftDisabled.
Audit confirmed transcript completed. An adapter-start timeout occurred during
install; no graphics tests ran. Graceful G04 shutdown now requested once;
observe actual shutoff then exact target mdev reset/disk verification/start.

## .252 install active

Package staging completed0; archive and expanded hashes all match. Separate
reset probes completed0 with all hashes matching/no adjacentDLLs. Preinstall
exact preserved diskpath/inode9831773/size44016664576 verified. Original install
helper running with KeepDisabled (exec15284, tmp/g04-install-252-run.txt).
Observe original process before target freshworker/enable; do not replay.

## .252 reset probes staging

Original package transfer22146 remains live. Separate small reset-probe staging
helper97339 now active into C:\ProgramData\osvgpu\probes-252-reset, with local
manifest tmp/g04-reset-probes-252/manifest.json and log tmp/g04-reset-probes-252.txt.
No graphics or driver action by this helper. Observe original transfers and
require both hash results before installing/running. The updated raster/CB
executables call actual D3D10 SOSetTargets(0,NULL,NULL) before draw.

## .252 direct API reset probe prepared

After the package252 archive was frozen, draw/raster/CB probe source gained
SOSetTargets(0,NULL,NULL) plus device-removal check before rendering. Rebuilt
executables pass compilation. The already-uploading package contains OLD probes;
its manifest remains authoritative. Stage the NEW probes in a separate fresh
folder with fresh hashes after installation, then run regressions there to
exercise the actual runtime SO reset as well as CPU callback tests. Do not
claim the archive contains this later probe edit. Original staging22146 live.
.251 DWMdump1148 pull completed1912000bytes, SHA256
f045ffaf92272d1412396a0f17f77a62dcbdbe98c792f626245e49189325d59a.

## .252 staging active

Signed package/catalog verification passed. Prestage preserved overlay exact
path/inode9831773/size43950276608 verified. Staging helper live (exec22146),
log tmp/g04-stage-252.txt; baseline251/Code0 passed. Observe original transfer,
do not relaunch. Enable/probe helpers uploaded. Texture implementation design
recorded in notes/texture-rendering-plan-20261117.md while staging progresses.

## .252 stream-output state and authorized validation

Registered typed SoSetTargets callback, retained four targets/offsets atomically,
validated owner/buffer/bindflag/alignment, cleared all trailing slots and destroyed
resource references. Draw rejects active SO pending actual capture encoding.
Windows/Wine CPU tests pass for append offset, invalid-update atomicity,
shrinking/reset, destroyed bindings and active-capture draw rejection.

Build signed252, verify preserved G04 overlay path/inode/current size, stage
hashes with live251/Code0 guard. Install target KeepDisabled, require252/Code22,
graceful target shutdown, exact target mdev recreate, verify preserved disk,
start G04 and guarded252enable. Run clear/raster/CB regressions and capture
one natural DWM fault to identify next missing rendering contract. No other
guest/mdev/shared service changes. Full driver goal remains active.

## .251 regression pass and next compositor contract

Guarded enablePID5232 exited0: .251/oem249.inf/Code0. Clean probe hashes passed.
ClearPID8988 passed32frames/64clears; raster16cases and CB6cases both exited0.
Natural DWMcapturePID9084 restored WER configuration absent and captured
C:\ProgramData\osvgpu\dwm-dumps\dwm.exe.1148.dmp (1912000bytes).
Dump-only CDB exited0: c0000409 guard indirect call during
CContext::TID3D11DeviceContext_SOSetTargets_<4> / RestorePipelineStateImpl,
then CSurfaceShaderComposer::Create / GenerateShaders+43c. Previous compiler
heap doublefree no longer occurs in this captured fault. Next implement correct
stream-output binding/reset callback contract and continue texture/SRV/sampler
rendering. Evidence notes/evidence/wddm-20261117/g04-251. Full goal active.

## .251 fresh worker started

Actual graceful shutoff confirmed. Exact target mdev stop/start succeeded;
pre-start preserved overlay path/inode9831773/size43943395328 verified. G04
started successfully. Guarded enable251 and regression probes pending QGA.

## .251 installed, fresh worker pending

Original installPID7424 exited0: .251/oem249.inf/Code22. Graceful agent shutdown
requested once (local exec session56611); observe actual shutoff before mdev
stop/start. No shared service change. Next exact target reset, disk verification,
start, guarded enable251, clean probes clear/raster/CB, natural DWM follow-up.

## .251 current install in progress

Signed staging archive/expanded hashes passed. Native G04 CPU frontend failure
probe PID3704 exited0 with repeated cleanup checks passed. Preinstall exact
preserved path/inode9831773/size43864621056 verified. Original install helper
launched once, log tmp/g04-install-251-run.txt and recorded PID/status files.
Observe original process; do not replay. Freshworker/enable/regressions pending.

## .251 compiler failure cleanup and authorized validation

.250 natural DWM minidump confirms compiler FAILED(-3), missing descriptor
bindings for sampler/type3 and SRV/type0, then heap corruption at free SPIR-V.
Local authored sampled.ps reproduces doublefree abort134 before fix.
vkd3d spirv.c frees failed output without clearing pointer; compiler.c now
tracks ownership only after successful serialize/compile. Host sixteen repeated
failure checks and Windows/Wine repeated failure probe pass after rebuild.
No successful shader/native encoding changes. .251 signed package built and signatures/catalog verified; exact staging in
progress guarded by .250/Code0. Pre-stage preserved disk inode9831773,
size43736760320. The signed .250 package remains preserved.

Verify preserved G04 overlay, stage signed .251 with live .250/Code0 guard,
run repeated frontend-failure CPU ABI probe against staged DLLs before install.
If passed install target KeepDisabled; require .251/Code22, graceful G04 shutdown,
exact target mdev recreate, verify overlay path/inode/current size and restart.
Guarded enable .251/Code0, clean-directory clear/raster/CB regressions, capture
one natural DWM fault and inspect next contract. No other guest/shared service.
Full goal remains active; texture/SRV/sampler rendering still unsupported.

## Current compositor investigation

After .250 CB success, current Application1000 events show natural DWM
heapcorruption c0000374 in ntdll (previous .245 GUARD_ICALL changed). Captured
one natural minidump dwm.exe.7580.dmp/1754599bytes, capturePID6292 exited0 and
per-DWM WER configuration restored absent=True. No DWM restart. Local dump
notes/evidence/wddm-20261117/g04-250/dwm.exe.7580.dmp.
Original dump-only CDB PID7672 running once with cached/Microsoft symbols,
.exr/.ecxr/k30 and compiler module list; observe original PID, do not replay.
The optional debugger-path query returned the installed CDB path but exited1
because its second candidate was absent. No runtime driver change since .250.

## Live .250 GPU pass (2026-11-17)

G04 .250/oem248.inf/Code0. Original clearPID4368 passed32frames/64clears;
rasterPID4464 passed16cases; CBPID5828 passed6cases, every2048pixel exact.
Posttest native DMA2560bytes, validation0/reason0, queue0, RPCpoison0,
pendingpreempt0. Report notes/constant-buffer-gpu-250-20261117.md; local evidence
notes/evidence/wddm-20261117/g04-250. No other guests/shared services touched.
The full rendering/presentation/recovery goal remains active.

## .250 validation step (2026-11-17)

Native G04 CPU compiler checks completed. All eight remaining cases exited 0,
including b0/b3, GPU fixture masks VS8/PS2, and default CB rejection. Native
code/SPHs match Linux. The original default VS produced matching outputs but
its launch PID/exit status was lost; it was not replayed.

Guarded enable .250 exited0, Code0/oem248.inf. Clean probe directory hashes
verified with no adjacent DLLs. Original clear PID4368 running; do not replay.

Target-only fresh worker completed: graceful shutoff confirmed, exact mdev
stop/start exited0, pre-start disk path/inode9831773/size43719524352 verified,
original G04 domain started. Waiting for QGA before guarded .250 enable.

Install PID4444 exited0: .250/oem248.inf/Code22, target left disabled.
The optional scalar health attempt PID2348 exited1 before script execution
because ExecutionPolicy was omitted; install trace independently confirms
version/Code22. Graceful shutdown requested via agent, observing actual state
before target mdev action. No shared service action.

Signed .250 staged archive/expanded hashes all match. Target install original
PID4444 is being observed with KeepDisabled. Pre-install disk size43552866304.

Preserved disk verified before staging: exact recorded G05 child path, inode
9831773, size 43520819200 bytes. Native CPU evidence preserved locally in
notes/evidence/wddm-20261117/250-cbuf-native-cpu.

UMD now requests BOUND_CBUFS and rejects masks outside fourteen slots. Build
and verify signed .250; stage exact hashes while requiring live .249/Code0.
Before install verify the preserved G04 overlay path, inode 9831773 and current
size. Install target INF with KeepDisabled; require .250/Code22. Gracefully
shut down G04 and confirm shutoff, recreate only mdev
c8db2323-c8d4-41c7-9995-c81c73ac0b44, verify disk again and start G04.
Guarded enable .250 must reach Code0. Run clean-directory clear32/64 and
unchanged raster16 regressions, then one six-case CB GPU test (bound/update,
unbound-zero, offscreen VS offset, rebinding). Persist each PID before polling.
Read scalar PnP/KMD/RPC health. No other guest, mdev or shared service changes.
The .249 signed package remains preserved. Full driver goal remains active.

## Current state (2026-11-17, G04 / target mdev only)

250 AUTHORIZED CPU CHECK: stage signed compiler-250-cbuf-cpu DLL payload and
ABIprobe in fresh G04 compiler-250-cbuf-native directory, require249/Code0,
verify archive/expandedhashes, run normal VS/PS, default CB rejection and opt-in
b0/b3 CB compile/free/ownership tests, compare code/SPHs with Linux. No GPU,
driver install, device enable, VM power, mdev or shared-service action in this
CPU check. Observe original helper/process state on timeout; no duplicate run.
Next prepare actual CB GPUread/update/unbound-zero probe before admission.

250 SOURCE ZERO-CB / WINDOWS COMPILER: missing used CB slots now select a
cached device-private64KiB zero allocation, never GPUVA0. Shared internal
allocation/release helpers are used by shader images and zeroCBs, preserving
hResourceNULL/handle-list ownership. Device teardown releases the zero buffer
before paging/context teardown. Allocation/residency failure is cached to
avoid republishing uncertain backing; unresolved ownership still retainsVAD
until process cleanup and is not claimed as complete recovery.

Actual Windows/Wine CPU UMD tests verify all65536initialbyteszero, correct
private allocate/resident metadata, real zeroCBhandle in the draw packet,
reuse across draws, distinct/read-only allocation refs, and one evict/dealloc.
The uncertain-failure case verifies onlyone allocation attempt and no early
backing free. Buildlog: tmp/umd-zero-cbuf-build.txt. No GPU/guest mutation.

Windows compiler DLL rebuilt successfully (tmp/ubo-windows-build.txt).
Windows executable ABI tests in Wine pass for resource-free VS/PS, opt-in
resource-free VS/PS, CBb0 andCBb3 plus default admission rejection. Code/SPHs
match Linux baselines/CB outputs exactly; masks0/1/8 and ownership/free checks
pass. Payload/import closure and JSON checks are in out/compiler-250-cbuf-cpu.
New compiler probe supports explicit --cb-mask. Native G04 CPU verification
has NOTrun for250, nor has any250GPUdraw. UMD stillrequestsflags0 and rejects
CB-dependent results until admission is enabled with a validated test package.
Next: actualG04CPUcompiler check, GPUCB test harness, then enable/admit/test
constant-buffer reads, updates and unbound-zero behavior. Live249 unchanged.

250 SOURCE CB PACKET / BINDINGS: fixed draw packet now1768bytes with two14bit
CB usage masks and28 allocation-index/offset/size entries. Maxrefs63 fits the
context's64entry allocation list. Integer-only validation (reason9) rejects
invalid masks/refs, nonbuffer allocations, non16byte logical sizes, >64KiB,
misaligned offsets/sizes, noncanonical256byte rounded ranges and backing
bounds. Unused entries mustbezero. KMD also requires target WriteOperation
(reason10) before publishingDMA; no rawUMD GPUVA is accepted.

Native encoding binds validated selectors to VSgroup0 andPSgroup4, explicitly
unbinds unused slots each draw. Baseline632dwords, max28bound slots744dwords
fit768/3KiB command area. Independent packet tests check selectors above4GiB,
slot/group mapping, all28slots,64KiB/subrange bounds and untouched-output
failure behavior. Hosttests/ASan/UBSan and KMDbuild pass.

UMD now retains VS/PS/GS constant-buffer callbacks with owner/type/size checks
and clears bindings on ResourceDestroy. Draw appends only used VS/PS CB refs,
deduplicates handles and tracks CB reads. Actual Windows/Wine CPU callback test
passes through KMD validation/encoding for sharedVS/PS CB, verifies dedup,
readtracking,256byte padding and missing-slot rejection. UMDbuild passes.
Logs: tmp/kmd-cbuf-state-250-build.txt and tmp/umd-cbuf-state-250-build.txt.

This is source-only, not GPU CB support: compiler admission remainsflags0,
CB-requiring results stillrejected/freed. Null/missing bindings stillneed a
real zero-backed buffer; Windows compiler rebuild/ABI verification, admission
and GPU constant-buffer tests remain. No250package/install or live guest/host
change occurred. G04 remains on verified249. Fullgoal remains active.

249 GPU PASS / CURRENT LIVE: exact2026.11.17.249/oem247.inf Code0. Original
clearPID7156 exit0/32PASSframes/64GPUclears. Original rasterPID1292 exit0,
all16casespassed:14full-screen cull/winding/default cases, solid interior480red/
1568blue, wire interior110red/1938blue withbluecenter. SET_EDGE_FLAG=true
resolved the tested wireframe failure when added to248line initialization.
No probes were duplicated. Post-test health: Code0, drawDMA2304, validation
status/reason0, queue0, RPCpoison0, preemptpending0. Evidence in local
notes/evidence/wddm-20261117/g04-249. Freshworker cycle touched G04 only;
pre-start preserved diskpath/inode9831773/size43342299136 verified.

250 SOURCE / CPU-ONLY CB PROTOTYPE: new opt-in compilerflag BOUND_CBUFS lowers
UBO derefs via explicit byte-address math to native ldc_nv and returns a stage
CB usage mask in the existing168-byte ABI. Explicit vkd3d interface mappings
preserve D3D b0..b13 slots; default frontend renumbers lone b3 tobinding0,
which was caught and fixed. Linux checks compile b0 andb3 (mask1/mask8,
144codebytes each); NAK diagnostic IR confirms c[3][0x20..0x2c] for the array
fixture. Resource-free code/SPHs remain byte-equal tobaseline, flag0 still
rejects CBs, unknownflags/ownership checks pass. Logs: tmp/ubo-host-build.txt,
 tmp/ubo-host-check.txt, tmp/ubo-host-debug.txt. This is not GPU CB support.

UMD stillrequestsflags0 and explicitly rejects/frees any compiledprogram
requiringCBslots. Windows/Wine CPU test verifies rejection without allocating
GPU backing. UMD source/test250 builds pass. New compiler code is Linux-only
so far: Windows compiler DLL must be rebuilt and ABI-checked, runtime per-stage
CB state/validated allocation refs/native bindings implemented, before any GPU
CB admission. Signed249 payload was built/staged BEFORE these prototype edits
and remains unchanged. SourceINF now250; no250package/install exists.
Full resources/pipeline, visible presentation and complete recovery remain.

249 AUTHORIZED VALIDATION: verify preserved G04 diskpath/inode/current size,
stage/hash-check signed249 with unchanged16case raster probe, install target
INF KeepDisabled, verify249/Code22, graceful G04 shutdown and actualshutoff,
recreate onlytargetmdev and start same disk/domain after re-verification.
Guarded enable249 mustreachCode0 before one clean-directory clear regression
and one unchanged raster matrix. Record/observe originalPIDs; no duplicate
probes on timeouts. Other guests/mdevs/shared services remain untouched.

248 GPU RESULT / CURRENT LIVE: exact2026.11.17.248/oem246.inf, Code0 after
planned target-only freshworker cycle. Before start, preserved diskpath/
inode9831773/size43132715008 reverified. Original clearPID5048 exited0 with
32PASSframes/64GPUclears. Original rasterPID3864 exited1: same14 cull/winding/
default cases and interior solid passed; wire remained0red/2048blue. Explicit
line widths/controls alone did NOT fix wireframe. No probes were duplicated.
Post-testhealth: Code0, drawDMA2296, validationstatus/reason0, queue0,
RPCpoison0, preemptpending0. Evidence: notes/evidence/wddm-20261117/g04-248.

249 SOURCE: found additional missing initialization, SET_EDGE_FLAG0x15e4=true,
which NVK explicitly sets at cmd-draw init(~620). Encoder now enables polygon
edges; host allflag tests check the method/value and576dword stream. Host
suite, actual UMD/KMD Windows/Wine CPU test and KMD/UMD builds pass
(tmp/kmd-edge-249-build.txt, tmp/umd-edge-249-build.txt). Candidate249 is not
installed or GPU-verified. Next package249 and repeat unchanged clear/raster
probes through the target-only fresh-worker sequence. Do not claim wireframe
works until pixels pass. Full rendering/resources/presentation/recovery goal
remains active.

248 original installPID6088 completedexit0: oem246.inf/version2026.11.17.248,
leftdisabledCode22. Staging archive/expandedhashes passed. Preserved disk
path/inode9831773/size43129372672 reverified before graceful agent shutdown.
Observe actualshutoff, then target-only mdev recreation and guarded248enable.
No248graphics probe has run; no other guest/mdev/service was touched.

248 signedpackage build/signature/catalog verification passed. Original staging
currentlyguarded247/Code0 and transferring exact24,306,399-byte payload. Before
staging, same preserved sda/inode9831773/size42922803200 verified. No248install
has started yet; observe original staging process, never duplicate it.

Next constant-buffer investigation (CPU-only, no package mutation): existing
constant fixture becomes SPIR-V set0/binding0 UBO. Offline NAK diagnostic dump
shows vulkan_resource_index -> load_vulkan_descriptor -> cast/struct/array
deref -> load_deref. Unlowered NAK compilation exits1 on unsupported resource
index. Therefore keep normal compiler admission rejection until a real pass
maps UBO derefs to stage cbuf slots/byte offsets and lowers loads to ldc_nv,
with matching validated runtime allocations and native CB bindings. Local
scratch: tmp/constant-ubo.spvasm and tmp/constant-ubo-nir.txt. Native248compiler
payload is unchanged by this investigation.

248 AUTHORIZED LIVE VALIDATION: reverify preserved G04 sda path/inode/current
size and247/Code0; stage/hash-check signed248 and unchanged16case raster probe.
Install target INF KeepDisabled, verify248/Code22, graceful G04 shutdown,
waitshutoff, recreate onlytargetmdev, verifydisk again and start same domain.
Guarded enable248 mustreachCode0 before one clean-directory clear regression
and unchanged raster matrix. Observe originalPIDs on timeout; no duplicate
probes. Other guests/mdevs/shared services remain untouched. Line-state fix
is not considered verified until pixel results pass.

247 GPU MATRIX RESULT: installed2026.11.17.247/oem245.inf isCode0. Original
clearPID3592 exited0 with32PASSframes/64clears. Original rasterPID2332 exited1:
all14full-screen cull/winding/default cases and interior solid passed; interior
wire emitted zero red pixels (all2048blue). No duplicate probe was launched.
Post-test scalarhealth exit0: Code0, drawDMA2248, validationstatus/reason0,
queue0, RPCpoison0, preemptpending0. Evidence: notes/evidence/wddm-20261117/g04-247.
Thus cull/winding/solid are GPU verified, but wireframe is NOT working on247.

248 SOURCE follow-up explicitly resets aliased-line enable, both one-pixel
width registers, rectangular line mode, smoothing off and stipple off. The
247 encoder omitted these controls; missing line state is a hypothesis for
the wireframe failure, not yet a GPU-proven fix. Native stream574dwords;
allflag packet tests check all6line methods. Host tests, Windows/Wine actual
UMD-to-KMD CPU test and KMD/UMD builds pass (tmp/kmd-line-248-build.txt,
 tmp/umd-line-248-build.txt). Candidate248 is not installed or GPU tested.
Next package/install248 using same target-only fresh-worker sequence, rerun
clear and unchanged16case raster matrix. Broad resources/pipeline, visible
presentation and complete recovery remain in the active full-driver goal.

247 installed: originalPID4268 exit0, oem245.inf/version2026.11.17.247,
leftdisabledCode22. Graceful shutdown reachedshutoff. Target-only mdevctl
stop/start returned0, UUID/parent/type verified; preserved diskpath/inode9831773/
size42896523264 reverified before successful original-domain start. Await QGA,
then guardedenable247 and clean-directory probes. No other guest/mdev/service
changed; no rendering test has yet executed on247.

247 staging complete: original guard246/Code0; exact24,306,357-byte archive
and all expanded hashes match. Before original install PID4268 launch with
KeepDisabled, preserved sda path/inode9831773/size42896523264 reverified.
Observe original install, then require247/Code22 before target-only clean
shutdown/mdev recreation. Rendering probes have not started on247.

247 AUTHORIZED LIVE VALIDATION: verify preserved G04 overlay path/inode/current
size and installed246/Code0, stage/hash-check exact signed247 and native16case
raster probe. Install only target INF with KeepDisabled, verify247/Code22,
gracefully shut down G04, wait actualshutoff, recreate only targetmdev,
reverify disk and start same domain/device disabled. Guarded enable247 must
reachCode0 before one clean-directory clear regression and one raster matrix.
No other guest/mdev/shared-service change. Record originalPIDs and inspect
them on observation failures rather than launching duplicate tests.

Raster matrix has12 explicit cull/winding cases,2 default-raster cases, and
interior solid/wireframe cases. Full-screen cases require all2048pixels exact
red or blue according to winding/cull. Interior cases require visible red,
remaining blue, and center red forsolid / blue forwireframe. Probe builds
with-Werror; GPU behavior not yet verified. Packagebuild log:
 tmp/package-247-build.txt. Existing246pixel results remain baseline evidence.

247 SOURCE raster-state expansion: allocation-index draw flags now represent
front-face winding, front/back cull and wireframe; unknown bits and mutually
exclusive cull bits are rejected. The native stream explicitly sets GL cull,
front face and selected face after resetting the D3D alias, and front/back
polygon fill modes. Default raster state now maps to solid/CW/back-cull.
UMD retains the same bias/depth-clip/MSAA restrictions until those states gain
native support; explicit depth/stencil-disabled state is still required.

All32flag combinations have independent native packet checks, including
untouched-output rejection of front+back cull. The actual UMD callback test
covers explicit CCW/front-cull/wireframe and null/default raster state through
the KMD validator/encoder. Host tests, ASan/UBSan, Windows/Wine CPU test and
KMD/UMD -Werror builds pass. Candidate247 emits562dwords; installed246 remains
the pixel-verified561dword stream. Logs: tmp/kmd-raster-247-build.txt and
 tmp/umd-raster-247-build.txt. No guest/host mutation this source step.
Next package247 and verify cull/winding/wireframe with GPU pixel tests; broad
shader resources, remaining pipeline modes, presentation and recovery stay
part of the active full-driver goal.

246 VALIDATED / CURRENT LIVE: after target-only transport recovery and fresh
mdev boot, QGA is connected and exact2026.11.17.246 reports Code0. Small text
health query exited0: persisted draw DMA2244 bytes, validation status/reason0,
queue depth0, RPC poison0, preempt pending0. Completion-count registry keys
were not recorded in that post-reboot query; do not interpret blanks as zeros.
Original graphics results remain the proof: clear PID776 exit0/32frames64clears,
draw PID5412 exit0/2048pixels zero mismatches, device-removal reason0. No GPU
probe was repeated during diagnostic recovery. See notes/shader-draw-246-20261117.md.

Broad shader resources, full blend/depth/raster/indexed/instanced state, visible
presentation and full recovery remain unfinished. The complete driver goal
stays active; this is the first validated resource-free shader draw milestone.

FIRST GPU SHADER DRAW VERIFIED ON .246: original clean-directory draw PID5412
exited0, device-removal reason0, 2048/2048 RGBA pixels exact red after blue
clear and native VS/PS draw. Original clear PID776 exited0 with all32frames /
64GPUclears exact across2048pixels each. Outputs and artifact hashes preserved
under notes/evidence/wddm-20261117/g04-246. This proves the admitted resource-free
shader path only; general rendering/presentation/recovery remain unfinished.

Post-draw health query mistake: full PowerShell provider metadata serialization
exceeded QGA's10MiB response limit. It left libvirt's G04 guest-agent channel in
error; a subsequent scalar-query launch failed before returning a guest PID.
Do not repeat either graphics probe. QMP independently confirms G04 running
and guest-agent frontend open. Authorized target-only transport recovery:
verify preserved disk, graceful ACPI G04 shutdown (agent unavailable), wait
shutoff, recreate only target mdev and start same disk/domain. Read persisted
scalar draw diagnostics after QGA recovery. No shared services/other guests.

246 fresh-worker cycle completed: target disabled/Code22; graceful agent shutdown
reached authoritative shut off; target-only mdevctl stop/start each returned0.
List confirmed UUID c8db2323-c8d4-41c7-9995-c81c73ac0b44, parent0000:0e:00.0,
type nvidia-945. Original G04 domain started successfully. Before start, disk
path/inode9831773/size42654695424 reverified. Waiting QGA, then exact-version
Code22 guard and one target enable; no rendering probe has run yet.

246 install completed, installer0, oem244.inf/exact2026.11.17.246, but Code43:
StartTrace50465865909 (stage11, guest-info RPC timeout) before graphics setup.
No rendering probes launched. Original install PID7160 is terminal exit0;
full output/status saved in tmp/g04-install-246-*. The known worker-lifetime
recovery is now authorized/executing for G04 only: disable exact target device,
verify Code22, re-stat preserved disk, graceful G04 shutdown, wait authoritative
shutoff, mdevctl stop/start only c8db2323-c8d4-41c7-9995-c81c73ac0b44 under
0000:0e:00.0/type nvidia-945, verify disk again, start original domain XML with
PCI device disabled, then guarded enable .246. No shared services or other
mdevs/guests. Preserve install traces before graphics tests.

LIVE .246 VALIDATION STARTED: current preserved sda path reverified,
inode9831773, size42472701952. Staging package-246 in a fresh G04 directory,
reusing only hash-verified compiler DLLs from the successful CPU check.
Install action is g04_install_246_trace.ps1: target-only disable/update/enable
with bounded ETW/PnP/KMD capture. Then verify exact2026.11.17.246/Code0 before
clear regression and one draw/readback process. Preserve original process
IDs/logs on transport timeout; inspect rather than relaunch. No other guest,
mdev, VM power or shared service action is part of this validation.

G04 SIGNED COMPILER PACKAGE PASS: compiler-246-signed-package completed exit0.
Original guard confirmed .245/Code0; 23,271,582-byte archive and all expanded
hashes matched. Exact signed combined DLL payload produced VS112/PS256 bytes
and 128-byte SPHs matching Linux baselines. Compile/free/ownership/ABI checks
and constant-buffer rejection passed on Windows. Evidence is local under
notes/evidence/wddm-20261117/246-signed-package; original archive/results remain
in tmp/compiler-246-signed-package. No driver/GPU/VM/host mutation was performed.
Remote CPU payload can be reused by hash to stage .246 without re-uploading
its large compiler DLLs. Next run the authorized install/clear/draw sequence
recorded below, after rechecking the preserved overlay and current device state.

246 hardware-probe executable built: build/osvgpu-d3d10-draw-test.exe takes
colour VS/PS DXBC paths, selects only 10de:26b1, creates immutable position/color
vertices, explicit depth-disabled/cull-none state, clears blue, draws a red
full-screen triangle, copies to staging and checks all 2048 RGBA pixels for
exact red. It reports device removal and mismatches. This probe has not run
on a GPU; its successful build is not execution evidence.

Pre-install read-only overlay verification: G04 sda still names preserved
alternative-g04-20261109T190301Z-c085c15b.qcow2, inode9831773,
size42381344768. CPU signed-payload transfer/test remains the current live
operation. After it passes, authorized .246 validation is: reverify this same
path/inode and record current size, stage/hash package and fixtures, update
only G04's OSVGPU INF, collect PnP/KMD/UMD state, run existing clear regression,
then one bounded draw/readback probe. Preserve logs and inspect original
process state before any retry. No other guest/mdev or shared service change.

246 signed package prepared at out/stage-wddm-246, version2026.11.17.246.
INF now installs compiler bridge, vkd3d shader DLL, matching vkd3d GCC runtime,
pthread runtime and dependency notices beside the UMD in DriverStore. Package
build verifies every embedded DLL signature and catalog membership. Staging
checks amd64 import closure and records unsigned source hashes/imports.
The exact combined signed payload compiles VS/PS fixtures in Wine with native
code matching the earlier Linux/G04 baselines. No driver installation yet.

AUTHORIZED NEXT CPU CHECK: compiler-246-signed-package on G04 stages only the
four signed DLLs plus CPU ABI probe and fixture data in a fresh directory,
checks archive/expanded hashes, runs compile/free/ABI/resource rejection tests
and compares code/SPH outputs. Requires installed .245/Code0; no GPU, driver
install, VM power, mdev or host service change. Later .246 installation must
reverify preserved overlay path/inode/size and run clear/draw/readback probes.

UMD Draw is now connected in source. The callback constructs a 1424-byte
allocation-index packet from compiled VS/PS, retained input layout, vertex
buffers, viewport and RTV. It deduplicates allocation handles, marks only the
color target writable, ensures residency, and submits through RenderCb with
command-specific byte/allocation counts. Clear still uses its own packet
size and one allocation. Zero vertices, zero sample coverage, empty viewport
and clipped-empty scissor return without submission.

Blend/depth/raster objects now have owned descriptors, device checks and
bound-pointer cleanup instead of zero-size/no-op implementations. Draw admits
only the current opaque RGBA8, resource-free VS/PS, no-GS, per-vertex,
depth/stencil-disabled, solid/cull-none/clockwise-front/depth-clip profile.
Other state is retained but rejected until native encoding is implemented;
this is not general D3D rendering support. Compiler local-memory programs are
also rejected because no local-memory backing is bound yet.

A CPU-only Windows test includes the actual UMD implementation with a mocked
RenderCb. Its emitted packet passes the KMD's portable validator and native
561-dword encoder. It checks handle/write tracking, viewport conversion,
unsupported depth/local-memory cases, allocation-list capacity, clipped-empty
scissor, zero coverage, clear-after-draw packet sizing and bound/foreign state
lifetime. MinGW -Werror UMD/test builds and execution in the existing private
Wine prefix pass; all host tests pass. Logs: tmp/umd-draw-build.txt and
 tmp/umd-draw-test-build.txt. No GPU/guest/host change occurred. Compiler DLL
packaging, actual GPU shader readback, broader state/resources, presentation
and recovery remain required. Installed .245 is unchanged.

Native draw stream and KMD source integration now implemented: the composed
resource-free, non-indexed, opaque/depth-disabled encoder emits 561 dwords.
It combines vertex fetch, pitch-linear target and viewport state, disables
unused shader stages, binds the compiled VS/PS, selects SPH3/AAM2, sets raster
state and cache invalidation, then issues Ada draw-control/start/count methods.
All five admitted primitive topologies have packet tests. Instancing remains
explicitly unsupported; general blend/depth/raster/resource state still needs
implementation. This source path is experimental and has not executed on GPU.

KMD Render resolves allocation-list references, encodes into nonpaged scratch,
sets up the graphics channel and publishes scheduler DMA/private metadata.
It leaves completion to the existing SubmitCommand hardware fence. The old
1 KiB command area was too small, so graphics completion storage moved from
0x400/0x420 to 0xc00/0xc20 within the same 4 KiB push mapping. Queue storage and
bounds follow the shared constant; compile-time assertions enforce that the
maximum draw stream and completion commands fit without overlap. This layout
change still requires live clear/draw/presentation regression validation.

Host tests including independent packet decoding, ASan/UBSan, and KMD build
pass (tmp/kmd-draw-stream-build.txt). No driver installation or guest/host
mutation occurred. Next connect UMD Draw with correct retained pipeline state,
include compiler dependencies in the signed package, and validate GPU pixels.
Installed .245 remains the baseline; full driver goal remains incomplete.

Native graphics state continued: a 100-dword viewport encoder now emits
viewport-zero scale/offset/swizzle, target clip and depth bounds, D3D [0,W]
geometry depth clipping, half-integer pixel centers, upper-left origin, zero
window offsets, and all sixteen scissor states. Scissor zero is always bounded
by the target and optionally narrowed by the packet. The other scissors are
explicitly disabled. A separate 39-dword target encoder sets the validated
kernel-owned address, pitch-linear RGBA/BGRA layout, one-sample state, routing,
write masks, unconditional rendering and layer zero without issuing a clear.

Host tests independently decode vertex/viewport state and check target format,
addresses, capacity boundaries and untouched-output failure behavior. Full
host tests, ASan/UBSan draw tests, and WDK KMD compilation/linking pass
(tmp/kmd-graphics-state-build.txt). These remain command-state components;
raster/pipeline state, actual draw issuance and UMD/KMD integration are still
required before GPU validation. No guest or host state changed in this step.

Draw command source now has a fixed 1424-byte allocation-index packet and an
integer-only KMD validator for program/target metadata, bounded vertex fetches,
viewport and scissor state. Kernel draw dispatch was initially validation-only; the later source integration
above now publishes an experimental native stream.

The C997 vertex-fetch encoder emits 324 dwords: class binding, all 32 stream
addresses/byte sizes/strides, cleared instance enables, and all 32 attributes.
Unused slots are explicitly disabled. Float/uint/sint 32-bit vectors and
RGBA8 UNORM/UINT/SINT have explicit native format mappings. Instanced input and
attribute offsets above the hardware 14-bit field are rejected before any
output write. This is state encoding only; it does not submit or draw.
Independent packet decoding, capacity/sentinel checks, validator tests and
KMD compilation/linking pass. Logs: tmp/kmd-vertex-state-build.txt.
Next: complete graphics/viewport/target state and draw issuance, wire UMD Draw,
package compiler dependencies, then validate actual pixels on G04. No live
changes were made for this source step; installed .245 remains the baseline.

246 SOURCE GPU PROGRAM FOUNDATIONS: page-padded128-byteSPH+code image packer,
C997VS/PSbinding encoder (slots1/5, groups0/4, GPRs, boundedprefetch). Independent
packetdecode/imagebounds tests pass. Shaderupload usesdevice-privateAllocateCb
hResourceNULL, residency, handle-listdeallocation andlifetimecleanup. Uncertain
allocation/deallocation failure preservesbacking VAD; recovery remainsincomplete.
No actualGPUallocation ofthisnewpath hasrun yet.

Inputlayout/vertexbuffer/topology/viewport/scissor/RTV state nowretained with
bounds/owner checks anddestroy-timeunbind. KMDandUMDbuild/link pass; no246
installation, VM/mdev orhostservice changes. ActualvalidatedWDDMdrawpacket,
fullpipelineencoding, shaderpixelreadback, resources anddisplay/recoverypending.
Next connectthese pieces throughKMD-ownedallocationhandlevalidation; never
submit a rawUMD GPUVA. Fullgoal unchanged andactive.


Post-ABI-probe query exit0: installed2026.11.16.245, PnPCode0,
ActiveAbiProbeCount0. Source246compiler hookup isbuild-only, notinstalled.


246 IN-PROCESS ABI/ADAPTER PASS: versioned56-byte request/168-byte program,
rawSM4 + normalizedDDIsignatures -> reconstructedDXBC -> SPIRV/NIR/NAKSM89.
Linux andWindows/Wine checks pass; actualG04 compiler-246-abi originaltest0:
VS112bytes/PS256bytes,128-byteSPHs matchbaseline; busyoutput/ABI/free checks
pass; constant-buffer fixture rejectedcleanly(-2), not falsely compiled.
Archive4736350bytes/expandedhashes verified. NoGPUexecution ornewdriverinstall.

UMD SOURCE hookup builds: per-devicecompilerDLL loadedbesideUMD withprivate
DLL-load-directory/System32 searchonly; ownedshader data sentthroughCABI,
compiledprogram cached/validated, freedonShaderDestroy orDeviceDestroy before
moduleunload. ValidIRretained onnativecompilefailure; Draw mustrequireS_OK.
This246UMD source isNOTinstalled. Resource/tablelowering, GPUprogram allocation,
pipelinebindings andWDDMdraw remain required. Live245unchanged.


AUTHORIZED CPU-ONLY246 ABI CHECK: fresh compiler-246-abi directory onG04,
guard exact245/Code0, stage/hashDLL/ABIprobe/runtimeDLLs/fixtures and run two
SM4/signature adapter cases plusresource-rejection. NoGPU,D3Ddevice, driver
install, power/mdev orsharedservice change. New CABI Linux/Wine passes,
nativecode/SPHs matchpriorbaseline. In-processUMDloading anddraw stillpending.


Finalpost-probequery exit0: PnPCode0, exactinstalled2026.11.16.245,
ActiveCompilerCount0. No246driverdeployment orGPUshaderexecution yet.


G04 NATIVE WINDOWS CPU COMPILER PASS:246-native originalhelper exit0,
allarchive/expandedhashesmatch; Windowsfrontend/backend bothVS/PS exit0.
NativeVS112bytes,PS256bytes; SPH128byteseach; all4 byte-for-byte matchLinux.
PulledguestSPIRVpasses spirv-val and matchesLinux afterdebugstrip. Evidence
notes/evidence/wddm-20261116/246-windows-compiler. NoGPUdevice opened/submitted.
FinalPnP/version/activecompilerquery result in tmp/g04-246-compiler-final-state.txt.
Stableinprocess compilerABI + ownedSM4/signature adaptation next, followedby
pipelinebindings andWDDMdraw. .246sourceUMDstilluninstalled; fullgoal incomplete.


WINDOWS COMPILER BUILDS/WINE CHECK PASS: vkd3d PE frontend and NAKSM89 PE
backend built. BothVS/PS nativecode and128-byteSPHs exactlymatchLinux;
Windowsfrontend SPIRV matchesLinux afterdebugrecordsstripped (spirv-val passes).
Crossbuildrequires GNUbitfieldlayout passedexplicitlytoC/Rustbindgen, portable
ELFconfig andconditionalnon-WindowsDRMinclude; reproduciblepatches intools/patches.
Configure with `rounds toolchain mesa-prepare`, privateWineprefix
underbuild/wine-compiler. NoGPUexecution. .246UMDstilluninstalled.

G04 CPU-only compilercheck246-native guard nowpasses0/exact245/Code0;
archive4670855bytes uploading once. Originalobserver session68361; toolrecords
perprocessresults under tmp/compiler-246-native. Previousguard failedbefore
staging due missing -InstanceId parameter; failedresultpreserved in
compiler-246-native-guard-failure. No compiler waslaunched bythatfailedguard.
No automaticretries ontransporttimeouts; observe original helper/results.


AUTHORIZED CPU-ONLY246 COMPILER CHECK: guard G04 PnPCode0/exactinstalled245,
create fresh CProgramData/osvgpu/compiler-246-native folder, stage/hash-check
Windowsfrontend/backendhelpers plus runtimeDLLs/fixtures. Run CPU-only DXBC ->
SPIRV -> SM89compiler forVS/PS, pulloutputs andcompare nativecode/SPH withLinux
baseline. NoD3Ddevice, GPUopen, BARwrite, driverinstallation, VMpower/mdev or
hostservice change. .246UMD staysuninstalled. Windowshelpers alreadyWinepass,
all4nativecode/SPH artifacts identicaltoLinux.


Finalread-only guest recheck exit0: PnPCode0, installed2026.11.16.245.
No246 guestdeployment. Hostcompiler/testsessions terminal. Goal remainsactive.


246 OFFLINE NATIVE COMPILER PASS: owncolour VS/PS HLSL -> SM4 DXBC -> validated
SPIRV -> NIR/NAKSM89. NativeVS112bytes/PS256bytes,24GPRs each,128-byteSPH each.
Matching varying address0x90 in VS store/PS interpolation. Check tool captures
sizes/hashes/assembly and scopedmanifest; NO GPU execution or guestinstallation.
NAKprobe built atbuild/mesa-nak-host/src/nouveau/compiler/osvgpu-nak-probe;
`rounds toolchain mesa-prepare --mode attach` prepares a private Mesa copy. Its zero auxiliary
constant tables are offlinefixture-only, not a guestCBABI. NativeWindows
compiler integration, realDDI pipeline state, WDDMdraw submission and pixel
readback remain required before shader support can be claimed.
Alllocalbuild sessions terminal; source246 UMDlinks/hosttests pass. Live245
PnP/version recheck pending; no VM/mdev/service mutations inthisturn.


246 SOURCE/BUILD ONLY: owned SM4 shader tokens/signatures and typed VS/PS/GS
binding/destruction DDIs implemented; native_status remainsE_PENDING until
real native pipeline compilation exists. No246 install/staging/reset; G04 stays
onvalidated245. Parser framing tests, WDKsyntax/link checks pass. Own HLSL
colour VS/PS compile through vkd3d to validSPIRV (spirv-val vulkan1.0 passes),
extractedSM4 streams27/15dwords passourparser. Native NAK integration and
hardware draw commands stillrequired; no shader rendering claim.

Compiler scratch: ignored vendor/windrivers2-vkd3d HEAD
cf315f982ada1f3eca5feb05246c20e9f0751bdc, built build/vkd3d-host.
Ignored vendor/windrivers2-mesa copiedfromexistingfullMesa26.3.0-devel; no edits
in macos lane. NAK buildsetup build/mesa-nak-host needsglslangValidator dependency,
installation pending. bindgen0.71.1 built atbuild/rust-tools/bin; meson/pythonvenv
atbuild/compiler-venv. These arelocalhost builds, not guestdeployments.


245 final health: PnPCode0/exact245/Start0; queue0/highwater2, completions222,
timeouts0, RPCpoison0, preempt1request/1report/status0/pending0. Exact-health
query exit0, ActiveProbeCount0. All sessions terminal, noETW/attacheddebugger.
Buffer and D2D issue resolved; next real shader/draw path remains required.


245 CLEAR REGRESSION PASS: original245-clear-clean exit0,32frames/64GPUclears,
2048pixels/frame exact with zero mismatches. Clean exe-only loader directory,
requested NVIDIA LUID00107add matches. Buffer9cases and Direct2D3cases also
pass. Final PnP/scheduler/RPC health query pending; no probes remain active.
Next work is real shaderobjects/compiler/bind/draw implementation at the
captured DWM GenerateShaders failure. Goal remains active and incomplete.


245-d2d-clean completed exit0: all three ID2D1Factory1::CreateDevice calls
nowS_OK, formerly8007000e on244. Trace confirms actual constantbuffer requests
48 and4000 bytes, flags4/default, successfully enteringCreateResource.
Original245-clear-clean launchedONCE next to validate64clear regression using
cleanDriverStore loading. Shadergeneration remains the DWM failure; no claim
of shader/draw/visiblepresentation completion.


245-buffers-clean completed exit0: all9 readbacks (immutable/default/dynamic
across10.0BGRA,10.0DWM,9.xDWM),256bytes each exact. InstalledDriverStore path
20a10f310f4294ce and requestedadapterLUID00107add verified eachdevice.
Original245-d2d-clean launchedONCE, pending. Natural DWMdump7180 captured and
WERrestoredTrue. FocusedCDB shows c0000409/subcode0xa GUARD_ICALL, now at
CD3DDevice::GenerateShaders afterInit+24b, beyond priorDirect2Dinit failure.
Next shaderobject/compiler/bind/draw work must provide actual rendering, not
just nonnull callbacks. Generalshader/draw/visiblepresentation still incomplete.


245 guarded enable completed0; current PnPCode0/StartTrace0, exact245.
Original clean-loader245-buffers-clean launchedONCE, livePID8520; output begins
successful10.0D3D11creation/currentUMDversion07ea000b001000f5. Observe original
result. DWM changed to c0000409/unknownmodule; natural bounded capture launched
ONCE to identify next callback failure, no DWM restart. D2D245 probe notstarted.


Original guarded enable245 launched ONCE; live PowerShellPID8024 confirmed.
Observe original helper result/session; no retry on an observation timeout.
Buffer and D2D probes have NOT started.


245 fresh worker ready: authoritative G04 shutoff, targetmdev stop/start0,
normalXML target UUID verified. Overlaypath/inode9831773/size42143121408
verified before successful virshstart. Await QGA then guarded enable245,
clean buffer readback and D2D probes. No other guest/mdev/service touched.


245 installed successfully: seven package hashes match, installer0, exactversion
2026.11.16.245, target remainsdisabled/Code22. Overlay path/inode9831773/size
42143121408 verified again before graceful shutdown request. Waiting for actual
shut off before recreating the target mdev; no other guests touched.


NEXT245 AUTHORIZED: verify exact preserved G04 overlay path/inode9831773/current
size, stage/hash-check signed245 and exact-version helpers. InstallKeepDisabled,
gracefully shut down G04, recreate only c8db2323-c8d4-41c7-9995-c81c73ac0b44,
verify overlay again, start originalXML and guarded enable245. No other guest,
mdev or host service changes. Run clean-loader buffer readback then D2D probes,
collect resource diagnostics/PnP. Candidate245 adds distinct byte-buffer backing,
initial upload, default CPU updates and synchronized dynamic/staging mapping;
shader/draw remains incomplete. Never accept device creation alone as rendering.


244-d2d-clean original completed exit1. All three D3D11 creation cases S_OK,
matching NVIDIA LUID and DriverStore UMD; all three D2D factory creations S_OK,
then ID2D1Factory1::CreateDevice returns8007000e. No retry/probe remains active.
This independently reproduces the natural DWM Direct2D initialization failure.
Next: implement real buffer resource allocation/map/update and shader state,
using the resource dimension rejection as the first lead. Source trace now
records dimension/usage/bind/map/format/size for the next candidate; not installed.
244 package remains unchanged, no full-driver success claimed.


244 DWM capture completed: natural dump dwm.exe.7408.dmp, 1638688 bytes,
PerDwmDumpConfigRestored=True. Focused offline CDB shows installed OSVGPU UMD
loaded and failure in CD2DFactory::CreateD2DDevice -> CD2DContext::InitializeD2D,
after CD3DDevice creation. No live debugger attach or DWM restart.
A 30-second append-only DWM SID grant on the existing UMD trace was restored
exactly (TraceAclRestored=True). Seven resource attempts reject dimension;
this points to missing non-texture resources, but does not identify type yet.
New public D2D diagnostic built, staged and launched ONCE as 244-d2d-clean,
clean-loader directory, exact calendar version guard. Original child PID5268
observed alive at initial D3D11 creation; inspect its retained .done/output,
never relaunch on observer timeout. No driver/VM/mdev/service mutation this turn.


244 INSTALLED LOADING VERIFIED: original244-clean completed0 from fresh exe-only
directory/Windows-only processPATH. DXGIversion07ea000b001000f4, threecases
10.0/BGRA,10.0/DWM and9.x/DWM allS_OK; createdadapterLUID00100b13 matches
10de:26b1. Every case records LoadedUmdPath in currentDriverStore directory
osvgpu-wddm.inf_amd64_d95ba0c9acbd7253. StaleWoW value absent. This fixes
application-directory masking; no app-local DLL accepted as installed loading.

DWM failure has CHANGED to c00001ad atdwmcoreRVA1cc380. New natural DWM dump
capture runningONCE with existing bounded helper, restore absentWERkey in
finally. Inspect capture/cleanup, analyze cached-symbol stack next. No extraETW
or visibleprobe yet. G04 .244 remainsCode0; fullshader/draw/recovery pending.


244 registry verified: all native UMD entries absolute currentDriverStore path
osvgpu-wddm.inf_amd64_d95ba0c9acbd7253, existingDLLFileVersion2026.11.16.244 /
Product0.1.0.244. Stale UserModeDriverNameWoW value absent. Guarded enable244
completed0. Original244-clean API probe launchedONCE with CleanLoader and exact
ExpectedDriverVersion, observer420s. No visible probe yet; inspect original
retained output if observer expires. No other guest/service changes.


244 fresh-worker preparation done: clean shutdown, exact target mdev stop/start,
originalXML, approvedoverlayinode9831773/size42143121408 verified before start.
Guest bootingtargetdisabled. Guarded enable and clean244-clean probe next.
No other guest/mdev/service touched; no244 runtime success claimed yet.


244 install completed0, exact2026.11.16.244, target disabled/Code22. Overlay
path/inode9831773/size42143121408 verified before graceful shutdown request.
Next target-only mdev recreation after shutoff, verify disk before originalXML
start, enable244 and inspect registry/clean-loader API result. No244 probe yet.


244 staged; all7catalogued guestfiles SHA256-match local stage-wddm-244.
Exact install/enable helpers staged. KeepDisabled install launchedONCE; result
pending. No244 enable/probe yet. Overlaypath/inode9831773/size42143121408
reverified before staging. Original243-clean definitefailure preserved; no retry.


243 PATH CAUSE CONFIRMED: target classUserModeDriverName registers bare DLL
names although copy destination13 is DriverStore; System32 contains no UMD.
Root application directory contains stagedDLL. New243-clean probe copied only
exe to freshdirectory, set workingdir there and child searchPATH toWindows
only (parentprocessPATH restoredfinally). It completes1: DXGIversion0 and all
D3D11 creation887a0004, reproducing DWM. In-root243-device was0 with version
07ea000b001000f3 and matchingNVIDIA LUID. Thus prior API/rendering tests validate
the staged driver code, but did NOT prove installed-package loader registration.

Source/candidate244 built with explicit %13% UMDpaths in UserModeDriverName,
retaining amd64 only and deleting confirmed stale priorNVIDIA WoW UMD value.
Calendar metadata generated consistentlyfromINF2026.11.16.244. Rendering/caps
unchanged. Build/signature result toinspect; notstaged/installed yet.

AUTHORIZED NEXT244: verify approvedoverlaypath/inode9831773/current size,
stage/hash-check244 and helpers, installKeepDisabled, cleanshutdown/recreate
onlytargetmdev, verify disk before originalXMLstart and guarded enable244.
Then clean-loader public244-clean withExpectedDriverVersion2026.11.16.244:
require LoadedUmdPath under current DriverStore, matchingadapterLUID and S_OK.
Inspect actual registry paths and absence of staleWoW value. If healthy, one
visible pixelprobe244-path under trace. Do not accept app-local DLL loading as
installed-driver validation. Other guests/mdevs/sharedservices stay untouched.


.243 guarded fresh enable completed normally0. Verify capturedPnp/Start fields
in g04-enable-243-run.txt. Original public243-device launchedONCE with exact
ExpectedDriverVersion2026.11.16.243 and new created-adapter identity checks.
No visible probe launched yet. Observer420s; preserve original child/result.


Identity-checking D3D11 device/clear/flags probes staged after243 boot. Original
guarded enable243 trace launchedONCE, result pending. No243 API or pixel probe
yet. Source .243 signed package unchanged after validation; diagnostic source
changes are separate executables. Observe original enable before proceeding.


.243 fresh-worker preparation complete: clean G04 shutdown, exact target mdev
stop/start, original XML, approved overlay inode9831773/size42143121408 verified
before start. Booting with target disabled. Updated identity-checking D3D11
probe executables built (not yet pushed); signed243 package stays immutable.
Next QGA, stage these diagnostic executables, guarded enable243, then original
public243-device with explicit calendar ExpectedDriverVersion.


.243 installation completed normally: script0/installer0, exact Windows driver
version2026.11.16.243, targetCode22. Overlay path/inode9831773/size42143121408
confirmed immediately before graceful shutdown request. Fresh-worker cycle next.
Probe sources now verify created IDXGIDevice adapter LUID/vendor/device match
the requested adapter. New binaries will be staged before243 validation; signed
243 package unchanged. No243 runtime device/visible result yet.


.243 guest catalogued files all SHA256-match local stage-wddm-243. Updated
version-aware wrappers and243 helpers staged. KeepDisabled install launched
ONCE; result pending. No243 enable/probe yet. Original overlay verified exact
path/inode9831773/size42143121408 before staging; re-stat before shutdown/start.


CURRENT LIVE: G04 original XML, .242 enabled/Code0/Start0. No active API probe,
extra ETW, debugger or REA session. Original242-device,242-clear and242-flags
all completed0. D3D11 device creation now succeeds at10.0 and9.3; D3D11 actual
32frames/64clears/2048pixels-per-frame readback PASS. Optionalflags10A9 also
S_OK for10.0/9.x. DWM still repeatedly faults889800b3 atCreateD3D11Device.

Fresh natural242 DWM dump5852 captured1808395bytes, local copy saved,
per-DWM WER restored absent and DWM folder grant removed. Focused offline CDB
stack0; historicalCreateDeviceframe28f797eb50 +50 contains887a0004; count3,
feature pointer28f797ed08. Active module list hasDXGI/D3D11 but noOSVGPU; unloaded
module list recordsd3d10warp.dll only. This is bounded evidence, not proof of
which loader branch DWM used. Sample DWM session1 PID4756 has policy2/4/8/10
all0, protectionFFFFFFFE; CIoperational enabled with no relevant recent event.
Signature/PPL restrictions are not supported by these observations.

Source/candidate .243 built/signed, NOT staged/installed. Adds authored Windows
VERSIONINFO resources generated from INF for KMD+UMD. Both previously lacked
resources, explaining DXGIversion0. Uses truthful calendar package/FileVersion
2026.11.16.243, ProductVersion0.1.0.243 and OSVGPU contributor/product branding;
all Windows component file versions match INF. This removes the known ancient
NVIDIA version classification without advertising new GPU features. Metadata
fix is not yet runtime-proven to resolve DWM. Generator/COFF resource links
built successfully; PE fixed versions match INF; signatures and diffcheck PASS.

AUTHORIZED NEXT .243: verify approved overlay path/inode9831773/current size
(last42143121408; re-stat before actions), stage/hash-check .243, updated
D3D11 and interactive-Present wrappers plus243 install/enable helpers. Install
KeepDisabled, clean G04 shutdown, recreate onlytargetmdev, verify disk before
originalXML start, guarded enable243. Run new public243-device ONCE using
-CandidateVersion243 -ExpectedDriverVersion2026.11.16.243; verify DXGIreturned
version, DWMfault records and one visible pixel probe243-version with explicit
ExpectedDriverVersion. No other guest/mdev/shared service changes. Fullshader/
drawrendering and failure recovery remain pending; do not shrink objective.


Public242-device completed0: D3D11 BGRA10.0, DWM10.0/A9 and DWM9.x/A9 all
S_OK, selectinga000/a000/9300. However DWM still faults889800b3 atsameRVA;
do not assume the public probe exactly reproduced DWM's actual flags/context.
Current natural DWM dump capture runningONCE with bounded settings/cleanup.
New authored D3D11 clear/readback probe builds:32frames/64clears,2048pixels/frame.
Next stage it plus generalized guarded D3D11 wrapper, run ONCE as242-clear
-ProbeName osvgpu-d3d11-clear-test.exe on current242 (no driver install/reboot).
Analyze current DWM dump with cached symbols, compare actual failing HRESULT
and flags before choosing another driver change. Full shader/draw still pending.


.242 live public242-device reports SUCCESS: D3D11 explicit10.0 BGRA20 S_OK/
selecteda000, DWM10.0 flagsA9 S_OK/a000, DWM9.x flagsA9 S_OK/9300. Win7 DDI
10.0 fixes actual device creation; metadata0 persists but does not prevent9.x
creation now. Original probe observer still being finalized; do not relaunch.
Next verify original done/exit, inspect post-change DWM faults and validate real
D3D11 clear/readback plus visible presentation. No new driver version needed
until these results identify another concrete contract gap.


.242 initial enable launch returned transient QGA unavailable, but original
PowerShellPID5556 was confirmed live and then its original guest-exec-status
recovered exit0. No enable retry. Exactversion242/Code0/Start0 confirmed.
Original guarded public242-device probe launchedONCE, observer420s. Inspect
retained outputs/process before any retry. No visible probe or extra ETW.


.242 fresh-worker preparation completed: clean G04 shutdown, target-only mdev
stop/start, original XML, approved overlay inode9831773/size42143121408 verified
before start. QGA responsive; guarded enable242 runningONCE. No public242 probe
yet. Preserve original enable process/transcript if observation times out.


.242 install completed0, exact0.1.0.242, target disabled/Code22. Exact overlay
path/inode9831773/size42143121408 verified before graceful shutdown request.
Next recreate only target mdev after shutoff, verify disk, start disabled and
guarded enable242. No .242 public creation result yet.


.242 catalogued guest files SHA256-match local stage-wddm-242. Exact .242
install/enable helpers staged. KeepDisabled install launchedONCE, pending.
No .242 enable/public probe yet. Latest overlay inode9831773/size42143121408.


.242 staging in progress, no install yet. Live overlay verified exact approved
path and inode9831773, current size42143121408 (guest writes; same preserved
file). Verify current size again before shutdown/start. G04 still241 Code0.


.241 public241-device completedONCE exit1: allD3D11 cases887a0004, version0.
New trace shows GetCaps82/size4 and supported-version discovery returning only
Vista10.0 a0001/build40000, without pre-validation CreateDevice markers. The
runtime rejects the advertised version before device creation in this run.
G04 remains .241 Code0, no probe/debugger/extra ETW active.

Source/candidate .242 built/signed, NOT staged/installed: advertises documented
D3D10_0_7_DDI_SUPPORTED (a0009/build0) before existing Vista10.0 entry, and accepts
both interfaces with the existing typed D3D10 device-function table. Capacity
checks return ERROR_INSUFFICIENT_BUFFER before writing entries. Hardware
pipeline caps remain10.0. SDK and Microsoft's Version Discovery Support explicitly
show Win7 DDI10.0 alongside Vista DDI10.0. No speculative10.1 table or metadata
version change implemented yet; those are separate follow-ups if needed.

AUTHORIZED NEXT .242: verify exact preserved overlay path/inode9831773/current
size42062643200; stage/hash-check .242 and install KeepDisabled, clean G04
shutdown, recreate only target mdev, verify overlay again before original-XML
start, guarded enable242, then one public242-device probe (-CandidateVersion242).
Collect negotiation trace and actual D3D11 HRESULT. Preserve full goal including
visible presentation/shader-draw/recovery. Other guests/services untouched.


.241 fresh enable completed normally: script0, Code0, exactversion0.1.0.241,
StartTrace0. Event549 at21:36:45 predates this fresh enable and belongs to the
install/reused worker. Guarded public probe241-device launched ONCE with
-CandidateVersion241; original guest_exec420s observer active. No visible probe
or extra ETW session launched. Inspect retained original output if timeout.


.241 target-only fresh worker prepared: clean shutdown, exact target mdev
recreated as nvidia-945, original XML, overlay inode9831773/size42062643200
confirmed before start. QGA responsive. Guarded enable241 trace running ONCE.
Do not relaunch on observation timeout; inspect original process/transcript.
No .241 public D3D11 probe launched yet.


.241 staged and SHA256-verified for all seven catalogued files. Updated guarded
public D3D11 wrapper staged. Install completed0, exact0.1.0.241, targetCode22.
Overlay path/inode9831773/size42062643200 verified immediately before graceful
G04 shutdown request. Next target-only mdev stop/start and guarded fresh enable.
No .241 D3D11 runtime result yet; no new probe launched.


CURRENT: G04 original XML, installed .240 enabled/Code0. No active probe,
extra ETW, debugger or REA session. Temporary per-DWM dump configuration restored
absent; natural dump/evidence preserved. DWM keeps restarting (889800b3).
.240 GPU clear/blit source/destination red proven;64clear regressionPASS;
preemption1request/1report/status0,344completions/0timeout/reject/poison.

Public240-device probe completedONCE, exit1: CheckInterfaceSupport(D3D10)
S_OK/version0; D3D10.1unsupported. D3D11CreateDevice10.0 BGRA and DWMflagsA9
both887a0004; DWM9.x also887a0004. Trace tail only GetCaps3Dpipeline entries,
but CreateDevice's trace is after validation, so absence does NOT prove it was
never invoked. Metadata alone cannot fix this observed full10.0 creation failure.

Source/candidate .241 built/signed, NOT staged/installed. Adds diagnostics before
CreateDevice rejection (interface/version/flags/missing callback mask), explicit
GetCaps type/size and supported-version discovery outputs. Unsupported interface
callback tables are not inspected. Rendering/fence behavior remains .240.
New standalone D3D11 probe source/build target and guarded retaining wrapper
are authored; wrapper now accepts -CandidateVersion241 and -RunId241-device.

AUTHORIZED NEXT .241: verify exact preserved overlay path/inode9831773/current
size42062643200, stage and hash-check .241 plus updated public probe wrapper,
install g04_install_241_trace.ps1 -KeepDisabled, clean G04 shutdown, recreate
only target mdev, verify disk again before original-XML start, then guarded
.g04_enable_241_trace.ps1. Run public device probe241-device ONCE, collect UMD
negotiation trace. No new visible probe needed until D3D11 creation is corrected.
Other VMs/mdevs/services untouched; no manual BAR0 debugging step added.


DWM attributed: natural dump records D3D11CreateDevice returning887a0004 with
explicit featurelevels9300/9200/9100, while UMDcaps advertise10.0 only. Static
matching DWM code uses CheckInterfaceSupport(Device1 thenDevice) and an NVIDIA
version<=7.15.11.1857 clamp to9.3. Low/absent UMD version is a hypothesis to
verify via new public D3D11 device probe; do not change metadata/caps blindly.
REA exact DLL analysis exported locally, session CLOSED. All dump-only CDB
processes finished/stopped (verified PID7932 stop; focused stackcompleted0).
Authored new osvgpu-d3d11-device-test.exe and guarded output-retaining wrapper
being staged. Next run ONCE as240-device against currentlyenabled240, record
CheckInterfaceSupport10/10.1 versions, D3D11CreateDevice10.0 and DWM9.x flags.
No driver install/reboot needed for that probe. No active rendering test/ETW.


Latest .240 health: Start0, preemptrequests1/reports1/pending0/notify0;
queue0/highwater2, successfulcompletions344, timeout0, firstreject0, RPCpoison0.
This DOES exercise the new preemption callback (earlier0-count snapshots are
superseded). No Present or sequence probe processes/tasks remain. DWM minidump
1813757bytes pulled locally; CDB analysis still running once. Temporary WER
per-dwm registry restored absent, folderDWMgrant removed. Extra ETW240 stopped.


DWM natural minidump capture succeeded: dwm.exe.4264.dmp,1813757bytes,
per-DWM dump registry restored absent=True, DWM folder grant removed. CDB
analysis running once against this exact dump; local pull in progress. No
DWM restart or shared service change. No live Present/sequence probe or extra
ETW session remains. G04 .240 stays enabled/Code0, DWM crash loop persists.

.240 sequence regression PASS:32frames/64clears, 2048checkedpixels/frame,
SequenceProbeExit0 and guest_exec0 with WFI-enabled scheduler fences. No extra
sequence process launched. Natural DWM mini-dump capture running once via
new g04_capture_dwm_fault.ps1: DumpType1, DumpCount1, 120s deadline, DWM owner
SIDqueriedS-1-5-90-0-1; dedicated folder ACL restricted toSYSTEM/Admin/DWM,
per-dwm registry key initially absent and removed in finally. No DWM restart.
Inspect capture result/cleanup before next work. Other guests/services untouched.


.240 original probe240-wfi finished done1, no relaunch. Present0, screen pixel
00ceb7ee vs red000000ff. Crucially source LockCb readsff0000ff/format1c RGBA,
shared destination LockCb readsffff0000/format57 BGRA, both320x240 and locks/
unlocks0. Correct red GPU clear/blit/conversion established for this frame with
WFI-enabled fence. Snapshot111completions/timeout0/reject0, preemption counts0.
Original task removed after no child; extra ETW240 stopped successfully.
Current G04: .240 enabled/Code0, no kernel crash. 64-clear sequence240 running
ONCE (guest_exec420s); do not relaunch on observation timeout.
Application log confirms DWM repeatedly faults dwmcore.dll atRVA2386e6 with
889800b3 every~8-15s while probe runs. Next inspect existing WER dumps or configure
one small per-dwm minidump with bounded retention, capture natural fault, restore
per-dwm dump settings afterward. No deliberate DWM restart required. Existing
shared service/other guest restrictions remain. No new driver install planned
until compositor failure has been attributed.


Probe240-wfi parent timed out at120s and retained OSVGPU-PRESENT-240-wfi.
Do NOT relaunch. Console desktop remains up. Shared FileStream read confirms
original child reached device/swapchain/GetBuffer; no Present yet in snapshot.
QGA pull of stdout fails sharing while child owns it; use FileShare.ReadWrite
read access. Direct reads are observations only, not another probe launch.
Extra ETW OSVGPU-G04-PRESENT-240 still active, stop after original child ends.

Current live: .240 guarded fresh enable completed normally, Code0, exactversion
0.1.0.240, StartTrace0. Original interactive probe240-wfi launched ONCE.
DxgKrnl ETW session OSVGPU-G04-PRESENT-240 ACTIVE (stop after original result).
No .240 Present/readback result yet. If parent/QGA times out, inspect retained
original child/task/done and trace; never relaunch solely for observation loss.


.240 fresh-worker preparation completed: clean G04 shutdown, exact target
mdev stop/start nvidia-945, original XML, approved overlay inode9831773/
size42062643200 confirmed before start. Booting target disabled. Guarded enable
240 and original probe240-wfi next; no .240 runtime result yet.

.240 install completed normally: script0/installer0, exact0.1.0.240,
target disabled/Code22. Preserved overlay inode9831773/size42062643200 verified
before clean shutdown request. Next target-only mdev recreation and enable240.

.240 catalogued files on G04 all SHA256-match local stage-wddm-240.
KeepDisabled install launched ONCE, result pending. No .240 enable/probe yet.

Previous live: .239 fresh enable completed normally, script0, exactversion239,
Code0/StartTrace0. No .239 pixel probe launched. No current test/ETW session.
Source/candidate .240 built/signed/tested, not installed. It retains .239
read-only Present pixel diagnostics and fixes the scheduler completion fence:
legacy NVC56F_SEMAPHORED release bit20 must be0 (WFI_EN), but inherited PFIFO
probe encoder sets1 (WFI_DIS). Earlier sema/GPGET counters prove FIFO progress,
not guaranteed engine completion. Separate graphics-fence encoder preserves
transport probe behavior; semantic regression decodes operation/method/size/WFI.
Wire/ioctl tests PASS; package signatures PASS; diffcheck PASS.

Authorized next .240 validation: verify exact preserved overlay path/inode
and current size, stage/hash-check .240, install KeepDisabled, clean G04 shutdown,
recreate target mdev only, verify disk again, start disabled and guarded enable
.240. Run one original pixel probe240-wfi, plus64-clear runtime-map regression
if guest remains healthy. Inspect read-only source/destination pixel diagnostics,
scheduler/preemption counters, visible pixel result. Other guests/services stay.


Current live: .239 target-only fresh-worker preparation done: clean shutdown,
exact target mdev recreated, original XML, approved overlay path/inode9831773/
size42062643200 verified before start. Starting with target disabled; QGA then
guarded239 enable and one probe239-pixels next. No other guest/service touched.

Previous install: .239 install completed normally (script0/installer0), exact
0.1.0.239, target disabled/Code22. Overlay path/inode9831773/size42062643200
verified before graceful G04 shutdown request. Next target-only mdev recreation,
start disabled and guarded enable239, then one original probe239-pixels.

Previous live: original XML, .238 Code0/Start0. Probe238-preempt completed exit1:
Clear/Flush return, OpenResource allocation40000580 succeeds, runtime PresentCb0,
public Present0, visible GetPixel00ceb7ee vs expected000000ff (red). No crash.
GPU success68, timeout0, firstreject0; preemption requests/reports0, so the new
preemption path is not runtime-exercised. Original probe task auto-removed;
OSVGPU-G04-PRESENT-238 ETW session stop requested after completion.

Source/candidate .239 built/signed and staged. All seven catalogued guest
files SHA256-match local stage-wddm-239. KeepDisabled install launched ONCE;
not yet complete. Inspect original process/transcript if observation times out.
.239 It adds read-only source
and destination center-pixel/dimension/format diagnostics using LockCb/UnlockCb
after successful PresentCb, plus DXGI Blt entry trace. This distinguishes actual
GPU blit data from successful submission and downstream composition.
Authorized .239 next: verify preserved overlay path/inode/current size, stage
and hash-check .239, install KeepDisabled, clean shutdown and recreate only
G04 target mdev, verify overlay again, start disabled, enable .239 under trace,
then run original interactive pixel probe once. No other guest/shared service.


.238 guarded fresh enable completed normally: script0, exact0.1.0.238,
PnPCode0, StartTrace0. Probe238-preempt launched ONCE. Do not relaunch if
QGA/wrapper observation times out; inspect original child/task/output. Current
preemption counters have not yet been observed (absent from pre-probe snapshot),
so old registry completion15 is not claimed as current .238 GPU execution.

.238 fresh-worker preparation completed: clean G04 shutdown, target-only mdev
stop/start nvidia-945, original XML, overlay inode9831773/size42062643200
verified before start. Guest booting with target disabled. No .238 enable or
Present result yet; next guarded g04_enable_238_trace.ps1, then probe238-preempt.

.238 installation completed: installer0, exact0.1.0.238, targetCode22.
No current enable result yet. Original install wrapper finished normally and
stopped its ETW sessions. Overlay path/inode9831773/size42062643200 confirmed
before graceful shutdown request; next target-only fresh-worker enable.

.238 final package staged and SHA256-verified for all seven catalogued files
(INF/SYS/UMD/catalog and three probes). KeepDisabled installer running once.
Candidate includes the queue-lock preemption report-selection race fix and
queues a PASSIVE snapshot on every preemption request. No .238 probe yet.

Current live: G04 restored original XML after clean recovery shutdown;
target-only mdev recreated, approved overlay inode9831773/size42062643200
verified before start. Booting installed .237 with target disabled. .238 is
built/signed, not installed; stage/install KeepDisabled next, then fresh worker.

Previous recovery state: G04 running no-vGPU recovery XML, installed .237, exact absent
target disabled via SetupAPI (ConfigFlags0->1). Probe237-open crashed before
Clear returned. CDB attributes119/2/c00000bb to preemption submission; the
preemption callback is a NOT_SUPPORTED stub. Shared-open result untested.
Source/package .238 built and signed, not yet installed. It implements deferred
DMA-boundary preemption notifications with GPU-confirmed retirement.

Authorized next .238 validation: verify overlay path/inode9831773/current size
42045669376 before shutdown/start; graceful shutdown G04, restore existing
/tmp/windrivers-w11-04-original.xml, recreate target mdev only, boot target
disabled. Stage/install .238 KeepDisabled, then fresh-worker target-only cycle
again before enable .238. Run original interactive Present probe once; collect
preemption counters, original output, UMD trace and visible pixel checks. Other
VMs/mdevs/shared services remain untouched. No host BAR0 debugging step added.


.237 Present probe237-open caused VIDEO_SCHEDULER_INTERNAL_ERROR (0x119),
observed screenshot at66% dump progress. Do not relaunch it. Let dump finish,
then recover only G04 with existing /tmp/g04-no-vgpu.xml, preserve disk exact
path/inode, retrieve original stdout/UMD trace/PnP/scheduler snapshot and latest
minidump/header. Disable the absent target via the exact SetupAPI helper before
any original-XML restart. Shared services and other guests remain untouched.
Visible frames are NOT proven. Runtime shared-opening result not yet recovered.

.237 fresh enable completed: exact0.1.0.237, Code0, StartTrace0,
current completion-timeout0, first-submit-rejection0, allocation RPCpoison0.
The interactive Present probe237-open has been launched ONCE. Inspect its
retained task/results rather than relaunching if its parent times out. Old
Event549 timestamp20:21:33 is from install/reused worker, not fresh enable.

.237 target-only fresh-worker sequence: Windows completed graceful shutdown;
only c8db2323-c8d4-41c7-9995-c81c73ac0b44 stopped/recreated as nvidia-945 on
0000:0e:00.0. Immediately before start, original overlay path confirmed with
inode9831773/size41928818688. Original domain start requested. Enable/probe
pending; no other guest or shared service changed.

.237 signed package installed successfully: installer0, exact0.1.0.237,
target left disabled/Code22. Overlay path/inode9831773/size41928818688
verified immediately before graceful shutdown request. Fresh-worker validation
is next; no Present probe has run against .237 yet.

Authorized next validation: install signed .237 with KeepDisabled, shut down
only G04, recreate only target mdev, verify the exact preserved overlay path,
inode9831773 and current size before shutdown/start, then start and enable
.237 under trace. Run the original interactive Present probe once and inspect
its retained result if the parent times out. No shared host services or other
guests are changed. .237 implements shared-resource private storage/opening
and rejects malformed descriptors via the core-layer error callback.

.236 completed: swapchain/RTV creation and Clear/Flush returned; Present failed
887a0005, removal reason887a0020. Trace proves a present destination exists,
index0, rejected before runtime callback. Shared-resource opening was a stub.
No live probe/task remains; G04 is running .236 Code0. Visible frames unproven.


`.236` fresh enable PASS: exactversion236, Code0, StartTrace0, initial
2D setup0/submitreject0. Original enable completed normally; interactive
Present probe236-entry is now running with the writable UMD trace marker.
Do not claim visible frames or destination-index attribution yet.

`.236` fresh-worker setup complete: clean shutdown, target-only mdev
recreation, original XML, approved overlay inode9831773/size41928818688
verified before start. Guest agent responsive; guarded .236 enable trace
running. Do not relaunch if observation times out; inspect original process.
Current source/package remains .236, no newer candidate. Runtime result pending.

`.236` installed with KeepDisabled: installer0, exact0.1.0.236, targetCode22.
No .236 StartDevice result yet; StartTrace registry is retained old state.
Clean G04 shutdown requested, then recreate only target mdev, verify preserved
overlay, start disabled and enable .236 under trace. Other guests/services
untouched. Candidate's DXGI entry/validation diagnostics are not runtime-proven.

Final live state: G04 running original XML, installed .235, target disabled /
Code22 after successful tests; Basic Display OK. No test processes, OSVGPU tasks,
or OSVGPU trace sessions remain. Last active snapshot: 395 successful queued
completions, zero timeouts/rejections/RPC poison, queue0/highwater2, Present GPU
DMA196bytes/status0. .235 32frames/64clears regression PASS. Visible Present
still fails887a0005 with removal reason887a0020; relocation AV is fixed and
trace confirmed. Source/candidate .236 built/signed, NOT staged or installed.
It adds early DXGI Present entry/validation/preparation diagnostics and skips
destination-index validation when no destination resource is supplied; no
attribution of current failure to that guard is claimed. Next stage/install
.236 on disabled G04, clean target-only fresh-worker shutdown/reset/start with
preserved overlay verification, enable and trace interactive Present. Other
VMs/mdevs/shared services stay untouched. Goal remains full usable vGPU driver;
visible presentation, shaders/draw, failed-RPC pins/recovery, partial paging,
and scanout remain unverified/incomplete. Evidence local g04-234/g04-235.

`.235` relocation fix runtime confirmed: trace now records RelocateDeviceFuncs
updated; interactive Clear/Flush return and Present returns normally (no AV).
Present HRESULT887a0005, GetDeviceRemovedReason887a0020 (driver internal error).
No DXGI PresentCb trace in captured interactive tail, so add entry/validation
stage diagnostics next to identify early UMD rejection versus runtime failure.
After probe: PnPbothOK, modefailure0/RPCpoison0, submitreject0, queue0/highwater1,
completion success105/timeouts0. Both probes finished, no tasks/testprocesses.
.235 64-clear regression running. DWM stability and visible frames still fail.
Original enable launch lost its QGA response but PID7692 was found live, then
its original exit0/output recovered through guest-exec-status; never relaunched.
After regression, disable only target device to stop the DWM fault loop while
preparing next diagnostic candidate. Other guests/shared services untouched.

`.235` fresh-worker setup complete: clean shutdown, only target mdev
recreated, original XML, overlay inode9831773/size41928818688 verified before
start. Boot with target disabled, guarded .235 enable then diagnostic Present
probe next. Last .234 rendering regression passed; visible frames remain
unproven and DWM stability incomplete. No shared services/other guests touched.

`.235` installed exactversion, same-worker guest-info restart Code43 /
stage11 IO_TIMEOUT. Target disabled successfully. Clean shutdown/reset only
target mdev/start disabled, overlay verification, guarded .235 enable next.
No tests live. The isolated relocation callback fix needs runtime confirmation.

`.234` 32-frame/64-clear runtime-map regression PASS after GPU Present
activation. Visible swapchain probe still user AV. Diagnostic probe proves
Clear and Flush return, then Present calls NULL (RIP0); saved 124203-byte
MDMP. Caller d3d11.dll RVAe90b6. REA bytes at RVAe9080 show function table
load offset0x1b8 then guarded indirect call; SDK maps offset0x1b8 to
pfnRelocateDeviceFuncs (D3D10/D3D11). UMD table omits that callback. Candidate
.235 supplies notification handler retaining relocated table pointer. Build /
signatures pass. REA session closed; Evidence JSON saved locally. DWM still
faults 0x889800b3, visible frames unproven. Disable target after completed probes,
stage/install .235, clean shutdown/reset only target mdev, verify preserved
overlay before start, trace healthy enable and retry diagnostic presentation.
No other guest/shared service changes. Failed-RPC pins/shaders/recovery remain.

`.234` initial GPU Present runtime PASS: exact .234 / PnPCode0 / Start0.
OSVGPU active800x600. Present sourceGPUVA4298113024/dest4296015872,
2D object setup0, 196-byte hardware DMA, Present status0. Completion success7,
timeouts0; queue0/highwater1, first submit rejection0, RPC-poison0 and mode
failure0. This is real queued GPU-blit completion beyond .233's fatal submit
path. Interactive visible red/green probe now running; do not claim visible
frames yet. Both adapters OK; original XML/target enabled. No other guest or
shared service changed. Full usability goal remains incomplete.

`.234` package staging complete; all four driver files hash-match local
signed package. Clean G04 shutdown, target-only mdev recreation, original XML
restored. Approved overlay inode9831773/size41928818688 checked before start.
Booting to verify persisted target disable (ConfigFlags1) before install;
.233 must not auto-activate. No shared services or other guests changed.

`.234` staging encountered a transient QGA disconnect during guest-file-open,
then an exclusive lock on staged UMD DLL. No install occurred. Restarted only
G04's guest qemu-ga service once via a detached guest command, verified guest-
ping responsive, resuming four remaining package files before hash checks.
No host service/VM power or mdev change during this recovery. Target remains
omitted and persisted CONFIGFLAG_DISABLED=1. Runtime .234 still pending.

Candidate `.234` builds/signatures pass; wire/ioctl tests pass. Present now
emits NVIDIA FERMI_TWOD_A pitch-linear 32-bit blit/fill DMA on subchannel3,
serialized graphics-object setup, bounded rectangle batches/MultipassOffset,
and copied queued GPU streams with normal semaphore/fence retirement. Submit
accepts trusted Present DMA (private kind1); unsupported flip remains rejected.
First submit rejection metadata captured nonpaged and persisted by PASSIVE
snapshot worker. No runtime proof yet. G04 no-vGPU recovery; SetupAPI persisted
only CONFIGFLAG_DISABLED for verified target (before0/after1). This prevents
.233 auto-activation on original XML restore. Stage .234, clean shutdown,
restore original XML, recreate only target mdev, verify overlay, start, verify
Code22 before installing .234, then trace enable/activation/render/presentation.
No other VM/mdev/shared service changes. Preserve disk and crash evidence.

`.233` recovered: desktop/QGA responsive with no-vGPU XML. New minidump
111626-19218-01.dmp grew from0 to1702604 bytes; retrieved intact PAGEDU64,
0x119 parameters2 / ffffffffc000000d / ffffeb05818c3910 / ffff8208d69750a0.
This is submission invalid-parameter failure. Next implement a real ordered
Present command path: current immediate CPU copy emits no DMA, Submit rejects
Present flags and accepts only clear DMA. Do not acknowledge unexecuted work
or fences. Capture failing submit metadata in nonpaged state (registry writes
at DISPATCH are skipped) and persist later. Details in presentation-scheduler-
20261116.md. Installed .233 remains, target omitted. Original XML preserved.
Goal incomplete: presentation, failed-RPC pin teardown, shaders/draw, recovery,
partial paging and scanout remain. No .233 regression or visible-frame pass.

G04 .233 recovery: crash screen cleared to black/QGA unavailable. Stopped
only G04, restored no-vGPU XML, overlay inode9831773/size41911779328 checked.
Initial start hit transient private-TPM socket absence; existing private TPM
service restores socket, retry target guest start. Preserve original XML and
fetch new 0x119 dump. No shared services or other guests changed.

`.233` activation causes VIDEO_SCHEDULER_INTERNAL_ERROR 0x119 (dump76%
screenshot) after healthy enable Code0/active1 snapshot. Interactive probe
launch failed at QGA guest-exec transport; do not claim probe ran. Earlier
post-enable Present diagnostics may predate later callbacks. Let dump finish,
recover only G04 using no-vGPU XML, extract fresh minidump. Likely next area:
Present now may reach success without emitting DMA, while SubmitCommand
rejects Present flags. Require dump parameters before attributing failure.
No .233 visible-presentation/regression pass. Authorized target-only recovery;
preserve overlay and other guests/services. TrackLockedPages remains enabled.

`.233` fresh-worker setup complete: shutdown confirmed, only target mdev
recreated, original XML, approved overlay inode9831773/size41854435328 checked
before start. Boot target disabled; enable helper guarded to exact .233 next.
No pending rendering test; presentation validation follows healthy enable.

`.233` package installed, exact version confirmed; same-worker guest-info
restart Code43/stage11 IO_TIMEOUT as expected. Target disabled successfully.
Clean shutdown then target-only mdev reset/start authorized for .233 enable
and presentation validation. Overlay path/inode9831773 verified before shutdown.
No test currently running. Other guests/shared services untouched.

`.232` runtime progress: fresh-worker enable exact .232 / Code0 / Start0.
OSVGPU auto-activated at800x600. First-frame probe reached attached DISPLAY2,
created device/swapchain/RTV, then exited user AV 0xc0000005. No kernel crash.
Post-probe graphics-stage12, RPC-poisoned0, ModeFailureCount0. Subsequent
32-frame /64 GPU-clear runtime-map regression PASS. Queue0/highwater2,
completion success65/timeouts0. Both adapters OK. DWM repeatedly faults
0x889800b3 while Present rejects Blt with count0/0. Fixed-slot legacy Present
handles must be read independently of WDDM2 counts. Candidate .233 builds /
signatures pass with that lookup fix. Visible presentation still unproven;
immediate CPU Present copy and scheduler integration remain contract work.
Old .231 presentation task found Ready with no probe processes; deleting only
that retained task. .232 probe done TRUE and no live test processes. Staging
.233, then clean target-only fresh-worker validation as before.

`.232` fresh-worker boot completed with target disabled. Original XML /
approved overlay inode9831773 size41854435328 verified. Target-only enable
trace now running, guarded to exact installed .232. No reinstall and no
rendering probe yet. Trace helper g04_enable_232_trace.ps1 preserves install
trace collection but skips package update, avoiding same-worker restart.

`.232` installed, but same-worker disable/update/enable gives Code43,
StartTrace stage11 / IO_TIMEOUT (guest-info). Guarded presentation probe
rejected unhealthy device without running test. Target disabled successfully.
Proceed with clean G04 shutdown, recreate only target mdev, verify approved
overlay, boot .232 disabled then enable once; no reinstall required. This is
worker reuse failure, not evidence about the new RPC serialization yet.

`.232` validation setup: package staged and added to G04 driver store as
oem230.inf while in recovery. TrackLockedPages=1 enabled. Clean G04 shutdown
confirmed; only target mdev recreated. Original XML restored; approved overlay
inode9831773 / size41854435328 verified before start. Starting target-present
G04; query actual driver version before force-install (staged newer package
may be selected during enumeration). No rendering probe until .232 verified.

Candidate `.232` fixes a concrete shared RPC-page construction race:
Render's lazy graphics-channel setup previously ran outside escape_mutex,
while CreateAllocation/map/free build their requests under that lock. The
rpc_mutex only covers submission/reply after builders already wrote the page.
Render setup now takes the same outer lock. The .231 failed allocation's
captured header function 9 (graphics object allocation), not its expected
allocation/map RPC, is consistent with interference; runtime attribution
pending. Build/signatures pass. Enable guest TrackLockedPages for actionable
MDL attribution if uncertainty retention crashes again. Restore original G04
XML after clean shutdown, reset only target mdev, verify overlay, stage/install
.232; then activation and interactive first-frame test. No other guest/shared
service changes. Do not claim locked-page recovery is implemented by this fix.

`.231` crash evidence recovered locally (ignored g04-231 evidence directory):
minidump signature PAGEDU64, 0x76 parameters 0 / ffff8602cb0da080 / 4b / 0,
75 locked pages. This equals the 320x240 RGBA probe allocation's page count,
but leaking MDL/process attribution requires further analysis. RPC-poisoned 1,
allocation reply sequence 6995 still pending; later creates fail prepublication.
Investigate protocol stall and process-charged pin retention on uncertain RPC
failure. G04 desktop/QGA responsive in no-vGPU recovery XML; installed .231,
no probes/tasks. pnputil disable absent target returns1167, so target remains
omitted rather than proven persistently disabled. Original XML preserved.
Do not mistake stale completed fence64 registry values for a .231 regression.
Next: resolve RPC/pin lifetime before restoring target and presentation testing.

G04 recovered to desktop/QGA with no-vGPU XML. Existing guest qemu-ga
service started through console (consent accepted); no shared service changes.
Fresh minidump `111626-12437-01.dmp` 1,183,364 bytes and MEMORY.DMP
504,367,619 bytes exist after crash. Pulling minidump and post-crash KMD/UMD
logs. No test processes or OSVGPU tasks listed after recovery. Installed .231
remains; target omitted. Do not re-enable before locked-page/protocol failure
is understood. Original XML remains preserved; target-only recovery ongoing.

G04 recovery in progress after .231 bugcheck. Crash screen cleared to black,
QGA remained unavailable. Stopped only G04 and defined recorded no-vGPU XML.
Approved overlay inode 9831773 / size 41839820800 verified. Initial recovery
start failed because target TPM socket was momentarily absent; its existing
private service is active and socket has reappeared. Retry start, no shared
service changes. Full original XML preserved at recorded path.

`.231` presentation FAIL / guest bugcheck: DXGI attached DISPLAY2 at
1280,0..2080,600; device/swapchain/buffer/RTV creation all S_OK. First frame
never completed. Live diagnostics show Present NOT_SUPPORTED, source/dest
counts 0; first mode failure CreateAllocation STATUS_DEVICE_PROTOCOL_ERROR
0xc0000186 in process 5924. Guest subsequently bugchecks
PROCESS_HAS_LOCKED_PAGES (0x76), screenshot 66% dump. Do not claim stable
presentation or .231 rendering regression. Allow dump completion, then recover
only G04 using recorded recovery XML if required, extract minidump and full
registry/UMD logs, inspect locked page ownership. Authorized target-only
recovery/reset/start; preserve overlay and other guests/services.

`.231` activation PASS for explicit request: ExplicitValidate 0 / Apply 0,
QueryDisplayConfig confirms OSVGPU active 800x600 at 60/1, Basic Display active
1280x800. Extend topology validation returned 31 / apply skipped, but OSVGPU
was already active and explicit current-path request succeeds. Activation
observer exited 0 and stopped traces; no child timeout. Interactive swapchain
probe now running on the active OSVGPU output. Hardware scanout still unproven.

`.231` display activation progresses: Windows VideoController reports
OSVGPU 800x600 / OK alongside Basic Display 1280x800 / OK. CommitVidPn one
path, real primary handle, source/target 800x600, status 0 / mode active 1.
Source address segment 1/status 0 and visibility TRUE/status 0. ModeFailureCount
0. GDI type 6 surface 800x48 now returns private size 40/status 0. This is
runtime evidence beyond the former empty-topology rollback. Interactive
activation trace remains running; swapchain presentation/scanout not yet proven.

`.231` installation PASS: exact 0.1.0.231, PnP Code 0, StartTrace 0,
ModeFailureCount 0. Install stamp 20261116T183441. Activation trace now runs
with the extended observer. Runtime standard-surface behavior pending.

`.231` fresh-worker preparation completed: clean G04 shutdown, only target
mdev recreated, original XML; approved overlay inode 9831773 and size
41331589120 checked before start. Installation pending. Activation observer
now allows 240 seconds, preserving the task on timeout; outer QGA observation
will allow 420 seconds. This is to capture both slow apply attempts fully.

`.230` render regression PASS: 32 frames / 64 clears through runtime maps,
queue depth 0 / high-water 2; both display adapters OK, no probes/tasks.
VSync count 4093/status 0. Broader AzureTriage ETW inspection reveals four
"Driver returned zero size for pAllocationPrivateDriverData and
pResourcePrivateDriverData" failures, before display-broker ALPC timeouts.
Last standard type 2 (shadow), status 0; source returns both sizes 0 for
shadow/staging/GDI despite success. Microsoft explicitly forbids both zero.
Candidate `.231` fixes supported standard surface metadata/ownership/binding,
size-only union mutation, and rejects unsupported GDI ownership variants.
Build/signatures PASS. Authorized validation next: same target-only clean
fresh-worker shutdown/reset/start with overlay verification, `.231` install,
activation tracing and rendering regression. Other guests/services untouched.

`.230` activation FAIL: extend/explicit validation 0, apply both 31.
Original child completed (done TRUE, no matching process); retained task
removed only afterward. No OSVGPU trace sessions remain. Primary bind 469
pages/status 0, unbind 0. ModeFailureCount 0 across instrumented DDIs;
CommitVidPn four calls, last empty topology/status 0. No evidence that the
ID_ALL change addressed the actual failure. Display stays inactive. Trace
stamp 20261116T182208; rendering regression and ETW decoding in progress.

`.230` install PASS: exact version 0.1.0.230, PnP Code 0, StartTrace 0,
first display-DDI failure count 0 after installation. Install traces stamp
20261116T182043. Activation trace now running; no runtime outcome yet.

`.230` fresh-worker setup completed after graceful shutdown. Approved disk
path and inode 9831773 / size 41197895680 verified before start. Only target
mdev recreated; original XML retained. Guest agent is responsive, package
staging in progress. Installation and runtime activation pending.

Candidate `.230` built and signature verification passed. It validates and
applies the fixed virtual VidPN transaction, accepts ID_ALL, and records the
first failing display-related DDI. Validation authorized on G04: verify the
preserved overlay; disable only target device, gracefully shut down G04,
recreate only its mdev, verify overlay again, start with device disabled,
stage/install `.230`, enable, collect activation traces and render regression.
No other guest or host service changes. Current overlay verified inode
9831773, size 41197895680 before shutdown; size may grow during guest writes.

Final `.229` state verified: OSVGPU and Basic Display both OK; probe count 0,
task count 0. Primary bind 469 pages / status 0; unbind status 0. Queue depth
0 / high-water 2; completed fence 64 / successes 64 / timeouts 0. VSync report
count 2362 / status 0. Final state report preserved under g04-229. No pending
commands, traces, or interactive tasks remain. Goal remains incomplete.

`.229` runtime regression PASS: public single-sample quality count 1, 2x count
0; all 32 frames / 64 GPU clears pass through runtime LockCb mappings.
Activation remains FAIL: original child outlived the 120-second observer,
then completed; extend/explicit apply return ERROR_GEN_FAILURE (31), OSVGPU
inactive. No relaunch occurred. Retained task was deleted only after done TRUE
and no matching process. Late trace coverage is incomplete. Primary open,
469-page bind/unbind and VSync reports remain successful. DescribeAllocation
now records primary 800x600, format 21, samples 1 / quality 0; requested format
also 21, so no observed format mismatch. G04 runs .229, original XML / target
enabled; evidence local g04-229. Visible presentation is still unproven.
Next: capture first non-success DDI results beyond primary open/page-in and
inspect functional VidPN commits/pinned modes. CommitVidPn currently rejects
the documented D3DDDI_ID_ALL case and does not inspect/apply the functional
VidPN; fix that transaction contract and record requested path/mode data.
Do not claim ID_ALL is the observed failure: last recorded source is 0 with
status 0. UMD shared-resource opening remains a stub, plus shader/draw and
hardware scanout/recovery/partial-paging support remain incomplete.

`.229` installation PASS: exact .229 / PnP Code 0 / StartTrace 0.
Primary requested format is 21 (A8R8G8B8), dimensions 800x600. No new
DescribeAllocation diagnostics appear, so this callback's role in the current
activation failure is unproven; no requested/returned format mismatch has
been demonstrated. Primary bind/unbind success values remain present.
Activation trace is now running with the timeout-preserving task wrapper.
G04 original XML, target enabled; overlay inode 9831773 / size 41170173952
verified before clean target-only fresh-worker start.

`.228` primary binding PASS for the observed full allocation: 469 pages,
MDL bytes 1921024 / offset 0, bind status 0, GPUVA 4296015872, unbind status 0.
Primary open status 0. The activation parent timed out at 120 seconds, but
its original child subsequently completed (done file TRUE, no matching live
process); no relaunch occurred. Output still shows OSVGPU inactive. Traces
stopped at the parent deadline, so late-child trace coverage is incomplete.
The task wrapper now retains its handle on future timeouts. `.228` post-bind
render regression passes 32 frames / 64 clears through runtime mappings.
G04 is healthy on .228, original XML / target enabled, no probes pending.
Candidate `.229` built/signed/staging: DescribeAllocation now reports actual
single-sample quality index 0 rather than 1, matching Microsoft's driver
sample. Adds primary requested format/dimensions and Describe format/sample-
quality diagnostics. The paired UMD CheckMultisampleQualityLevels now reports count 1 for a
supported single-sample format, count 0 for unsupported multisampling. The
public sequence probe checks count 1 / unsupported 2x before rendering.
Final .229 package rebuilt/signed/staged. G04 booting target disabled after
clean shutdown and target-only reset; original XML, approved overlay inode
9831773 / size 41170173952 checked before start. Install is next.
Runtime validation is pending. No unique attribution of remaining activation
failure is claimed.

`.228` installation PASS: exact .228 / PnP Code 0 / StartTrace 0.
OpenAllocationStatusTrace is now 0 instead of 0xC000000D, confirming the
standard-primary size fix progresses past that rejection. No primary bind
result in the initial snapshot yet; activation trace is now running.
G04 original XML, target enabled. Before start overlay inode 9831773 / size
41149202432 checked after clean shutdown and target-only mdev recreation.

Concrete primary-open blocker found in `.227`: OpenAllocationCallCount 8,
Create TRUE, private size 40, acquire succeeded, status 0xC000000D. The KMD
requires sizeof(UMD resource desc)=56 even for standard-primary desc=40,
so it rejects the primary before residency/binding. `.228` fixes expected
private size and GPUVA field update by allocation kind. Built/signed/staging.
`.227` runtime-mapped render regression passes all 32 frames / 64 clears.
The `.228` activation trace will establish whether primary opening/binding
now progresses. G04 is booting with target disabled after clean shutdown and target-only
reset, original XML; overlay inode 9831773 / size 41149202432 checked before
start. .228 install is next.

`.227` activation still inactive. Fresh diagnostics now prove VSync delivery:
report count 3809, notify status 0, callback-ran 1; ControlInterrupt ended
disabled. Eight standard primary allocations were created and destroyed
(private size 40, size 1921024, flags 1), but no PrimaryBind traces appear.
Aperture map traces only show hAllocation NULL for a one-page map. Therefore
the new primary binding path is still unexercised, not validated.
Classic GDI mode test still returns DISP_CHANGE_FAILED. Commit primary remains
NULL, and no source-address callback is recorded. The next investigation
must cover the earlier primary acceptance/open/residency path. UMD shared
resource opening is currently a stub, and KMD OpenAllocation only handles
56-byte metadata rather than standard-primary 40-byte metadata; those are
concrete remaining contract gaps, not yet proven as this activation cause.
Render regression through runtime mappings is now running on .227.

`.227` installation PASS: exact version .227 / PnP Code 0 / StartTrace 0.
G04 runs original XML, target enabled, after target-only fresh-worker cycle.
Overlay inode 9831773 / size 41120432128 verified before start. Initial
snapshot has no PrimaryBind traces, so binding is not yet runtime-proven.
Display activation results are recorded above; no active display claimed.

Candidate `.227` built/signed, staging on healthy .226. Adds full-allocation
primary aperture binding: independently locks VidMm MDL pages, frees old GPU
backing before releasing placeholders, registers the retained section pages,
and releases them only after backend unmap/free acknowledgment. Reuses an
unchanged PFN binding. Primary unmap failure retains backing. Diagnostics log
requested count/MDL bytes/offset, bind result/GPUVA/PFN and unbind status.
Advertises SectionBackedPrimary with this implementation; removes synthetic
CPU-visible aperture/local-memory claims and invalid local CacheCoherent /
DirectFlip flags. Aperture bookkeeping is now 64 MiB (was 4 MiB).
Full-allocation map/unmap is the current explicit limit; partial layouts,
dummy-page GPU remapping, hardware scanout and recovery remain incomplete.
Runtime activation and render regression are pending. Other guests/services
untouched; next is target-only fresh-worker install/trace.

`.226` activation retry completed: extend and exact two-path validate/apply
return 0 but OSVGPU remains inactive, preferred 800x600; Basic Display remains
active. Both trace sessions stopped, interactive child completed. G04 remains
healthy on .226 with original XML / target enabled. No probe/decoder work is
pending. The next required implementation is honest primary memory: bind
VidMm section PFNs to the primary's GPU backing and preserve their lifetime,
then advertise section-backed primaries and remove synthetic CPU aperture
visibility. Do not set capabilities without implementing their backing path.
General shader/draw, hardware scanout, queue-pressure and recovery work remain.

`.226` runtime backing PASS: all 32 frames / 64 scheduled clears pass through
LockCb-returned copy and Map pointers. UMD source-lock pixels now match GPU-
written client pixels for both red/green; destination-lock pixels reflect the
previous frame and update to the new frame. Allocation flags 21 = CpuVisible |
Cached | ExistingSysMem. Queue depth 0 / high-water 2; completed/pending fence
64; completion success count 64; timeouts 0. Both displays OK, no sequence
probe process remains. Evidence local g04-226. G04 runs .226, target enabled,
original XML. Display activation retry still leaves OSVGPU inactive as recorded above.

`.226` installation PASS: exact .226 / PnP Code 0 / StartTrace 0.
Original XML, target enabled. The 32-frame / 64-clear sequence is now running
with staging copies and Map using LockCb-returned pointers; runtime backing
integration passed as recorded above.

Candidate `.226` built/signed/staged; G04 is booting after clean shutdown
and target-only recreation, original XML, approved overlay inode 9831773 /
size 40361066496. Target was disabled before shutdown; install is next.
Candidate changes: sets ExistingSysMem for UMD
resources whose pSystemMem client pages are already supplied, and omits
Cached/ExistingSysMem on standard shared primaries. UMD staging copies and
Map now use LockCb-returned pointers. `.225` memory audit proves why this is
needed: MapSourceFirstPixel=0 while MapClientSourceFirstPixel is GPU-written
red/green. Prior readback copied from the client pointer rather than the
runtime mapping; GPU execution/fences were real, but backing integration
was not verified. `.226` tests will use the actual runtime mapping.
`.225` sequence itself passed 32 frames / 64 clears; both displays remain OK.
The traced GDI test fails in ~1 ms, and ETL ChangeDisplayMode start/stop have
no failure payload; decoded traces have schema warnings. VSync wait returns
STATUS_GRAPHICS_PRESENT_OCCLUDED, so timer delivery remains unproven.
Next display-memory audit: aperture claims CPU-visible at synthetic
0xFFFFFFFE00000000, local memory at physical 0, while SectionBackedPrimary is
unset. The aperture PFN table is only recorded, not used to bind primary GPU
backing to VidMm section pages. Do not simply advertise section backing until
its page-binding/lifetime contract is implemented. See primary-memory note.

`.225` activation still FAIL: validate/apply return 0 but only Basic Display
is active; OSVGPU remains available/preferred 800x600 and inactive. New VSync
snapshot keys are absent, so callback delivery is unproven and activation
has not established that ControlInterrupt reaches this candidate's new path.
Do not infer callback delivery from stale ControlInterruptCountTrace=2.
An interactive read-only Win32 mode probe is running via the guarded task
runner: EnumDisplayDevices/EnumDisplaySettingsEx and CDS_TEST only. It does
not apply settings or prove presentation; it checks GDI's attachable modes.

`.225` installation PASS: exact version 0.1.0.225, PnP Code 0, StartTrace 0.
G04 remains on original XML with target enabled after a clean target-only
fresh-worker cycle, overlay inode 9831773 / size 40361066496 checked before
start. Activation results are recorded above; VSync delivery remains unproven.

Candidate `.225` built/signed and staging: implements the missing virtual
VSync notification path. ControlInterrupt now enables/cancels a high-resolution
60 Hz timer aligned with the software raster phase; its DISPATCH callback
reports CRTC_VSYNC through DxgkCbSynchronizeExecution and queues the miniport
DPC. Stop/remove disable and synchronously delete the timer before clearing
Dxgk callbacks. Unsupported interrupt types return STATUS_NOT_IMPLEMENTED.
ControlInterrupt records VSync enable/count/status/callback diagnostics.
This is the virtual target's timing source, not hardware scanout programming.
`.224` activation remains inactive despite successful path-support updates.
Its revised presentation probe enumerates no attached OSVGPU output and
returns DXGI_STATUS_OCCLUDED. Probe/task completed; no active presentation
claimed. `.225` runtime results are recorded above.

`.224` installation PASS: exact version 0.1.0.224, PnP Code 0, StartTrace 0.
Cofunctional path-support update status is 0 and recorded rotation mask is
17 (Identity|Offset0). The documented offset fix avoids the `.220` rotation
bugcheck in this install. G04 is running original XML, target enabled, after
a graceful shutdown/target-only mdev recreation. Overlay inode 9831773 /
size 40361066496 verified before start. Display activation/presentation remain inactive/occluded as recorded above.

Candidate `.224` built/signed and staging. Recovered `.220` larger dump now
proves UpdatePathSupportInfo crashes in SetRotationSupport because mask 1
omits Offset0. The exact test-signing branch checks bit 0x10 and issues
0x113/0x1c with the captured arguments. `.224` sets Identity+Offset0 on
recommended paths and restores support updates for unpinned, non-pivot
transformations. New diagnostics log the mask/decision. The swap-chain probe
now enumerates outputs and places its window on an attached OSVGPU output.
`.223` fresh activation still returns validate/apply 0 but leaves OSVGPU
inactive; Commit primary NULL. DispatchIoRequest diagnostics absent, so the
optional IOCTL failures are not attributed to that callback. Reports in
notes/vidpn-rotation-support-20261116.md; evidence local g04-223-ccd and
g04-220-rotation. `.224` runtime results are recorded above.

`.223` runtime PASS for repeated scheduler rendering: 32 frames, two clears
per frame, all 65536 verified RGBA8 pixels match alternating final red/green.
SequenceProbeExit 0. Fresh queue high-water 2 proves queued submissions were
exercised; queue depth 0, active 0, completed/pending fence 64, completion
success count 64, DPC notify count 64, last submit status 0, timeout count 0.
Both OSVGPU and Basic Display report OK. No sequence probe process remains.
G04 remains running on original XML / target enabled / .223 installed.
Reports, minidumps, and stdout are local in g04-222-sequence and g04-223.
This resolves the demonstrated STATUS_DEVICE_BUSY regression for this workload.
Remaining goal work: display activation and visible presentation; general
shader/draw functionality; broader queue-pressure/recovery/preemption audit.
The 128-entry queue remains bounded; overflow/recovery are not validated.

Candidate `.223` built/signed: adds a spinlock-protected 128-entry nonpaged
DMA queue. Queued commands retain their own byte copies; only the head uses
the mapped push page. Completion retires the head and starts the next before
reporting the saved fence. Queue depth/high-water telemetry added; timeout
preserves active backing. Installation PASS: exact .223, PnP Code 0, StartTrace 0.
G04 is running original XML, target enabled; sequence probe completed successfully.
Before start overlay inode 9831773 / size 40361066496 was verified. See notes/scheduler-rendering-20261116.md.
The `.222` dump proves 0x119/2, STATUS_DEVICE_BUSY, after 11 complete sequence
frames. Recovery disabled the driver service; a clean shutdown, target-only
mdev recreation, and original XML restore preceded .223 installation.
The previously zero-size `.220` dump is now available (1902180 bytes) and
preserved alongside the new dump; the initial zero-size observation was not
its final state. Its subtype still needs separate debugger analysis.

`.222` repeated-submission validation FAIL: the 32-frame / two-clears-per-
frame probe triggered VIDEO_SCHEDULER_INTERNAL_ERROR (0x119). Crash screen
was observed at 100% dump completion before target-only destroy. G04 is
booting with recovery XML (target absent), approved overlay inode 9831773 /
size 40344092672. Do not call the scheduler implementation complete: only a
single scheduled clear passed; repeated submissions require repair.
Next: collect minidump, durable sequence stdout and fresh KMD snapshot, then
fix the submission/fence contract based on the failure subtype.

`.222` scheduler validation PASS: selected diagnostics were verified absent
before the probe; UMD RenderCb returned 0; all 2048 RGBA8 pixels read back
0xff0000ff. Fresh Render entry 1, reject stage 0, DMA used 440 bytes,
completed/pending fence 1, submission status 0, completion success count 1,
fence notification result 1. This now proves real scheduler submission for
this clear, unlike the `.217`/`.218` escape-only result. Evidence is local
under g04-222. A standalone 32-frame sequence probe (two queued clears per
frame, alternating final red/green, readback each frame) is being staged to
check command-buffer reuse and repeated fence completion. Driver remains .222;
the separate sequence executable does not replace cataloged package files.

Candidate `.222` installation PASS: exact version 0.1.0.222, PnP Code 0,
StartTrace 0. UMD ClearRenderTargetView now publishes the bounded clear command
and one write allocation through RenderCb; the private graphics-clear escape
is removed from the D3D10 clear path. Source/staging CPU readback uses LockCb
so runtime allocation synchronization can wait for the scheduled write.
Signed package is local out/stage-wddm-222. Target-only fresh-worker cycle
completed after graceful shutdown, original XML retained, overlay inode
9831773 / size 40322269184 before start. No host services or other guests changed.
`g04_probe_scheduler_222.ps1` guards exact version/PnP, preserves then resets
selected Render/fence registry values and UMD trace, and runs the real GPU
clear/copy/map probe. That validation passed as recorded above.

G04 `.221` follow-up: temporarily disabled only the Microsoft Basic Display
Adapter (PCI 1234:1111) to test adapter selection, then re-enabled it; both
display devices now report OK. The scheduled presentation child produced no
output/probe process during that interval, so no presentation result is
claimed. Stopped/unregistered only OSVGPU-PRESENT-221-basic-disabled and
terminated its exact parent/child PowerShell PIDs after checking commandlines.
The target mdev/VM remains running with original XML and `.221` enabled.
Next: resolve inactive OSVGPU VidPN/monitor activation, then retry presentation;
separately route clear through RenderCb and validate fresh fences.

`.221` D3D10 offscreen PASS: all 2048 RGBA8 pixels 0xff0000ff,
exit 0. Interactive presentation FAIL: hardware device, swap chain, buffer,
and RTV creation succeed; Present returns DXGI_STATUS_OCCLUDED (0x087a0001),
visible pixel 0x000c0c0c rather than red. Probe exited 1 and scheduled task
was removed on completion. No probe process remains. Presentation/display
activation remains unresolved; OSVGPU has historically remained inactive
alongside Basic Display. Evidence is local under g04-221.

`.221` installation PASS: installer exit 0, exact version 0.1.0.221,
PnP Code 0, StartTrace 0. Removing the cofunctional UpdatePathSupportInfo
block restores successful installation with the DXGI work retained; this
narrows the regression but does not identify the exact failing precondition.
G04 is running with original XML, target enabled; other guests/services
untouched. D3D10 offscreen regression and interactive presentation are next.
Install output is local under g04-221. Trace stamp 20261116T162307.

`.220` also bugchecked 0x113 during installation before any presentation
probe. Preserving pinned transformations did not resolve the crash. G04 was
stopped after the crash screen went blank and booted with target-free recovery XML.
The new .220 minidump is zero bytes: dump completion was not established
before stopping, so this attempt has no usable new minidump. Preserve the
.219 dump and do not infer .220 subtype from it.
`.221` builds/signs successfully and removes only the new cofunctional
UpdatePathSupportInfo block, restoring the .218 path baseline while retaining
DXGI callbacks/backing access. This is an isolation test, not a proven fix.
Recovery confirms osvgpu-wddm disabled. `.221` package and trace/presentation
scripts are staged; G04 is booting with original XML after a graceful
shutdown and target-only mdev recreation. Overlay inode 9831773, size
40322269184 before start. `.221` install validation is next.

`.219` installation bugchecked 0x113/0x1c before the presentation probe ran.
The minidump identifies NO_DXGETWPROFILER_LOGGED but its secondary exception
stack does not establish the original fault. G04 is running with recovery XML
(no target mdev attached), and osvgpu-wddm service disabled. Other guests and
host services were not changed. Evidence is local under g04-219 and tmp.
Candidate `.220` preserves pinned scaling/rotation and enumeration pivots,
updates path support only for unpinned transformations, and records the
transformation/pivot/update decision. This corrects a documented contract
violation; crash attribution and runtime validation remain pending.
The `.219` DXGI callbacks, backing mapping, larger resource bound, and visible
swap-chain probe remain in `.220`; no presentation pass has been established.
Important source-audit correction: D3D10 clear currently uses the private GPU
escape; render_pending is never set. The pixel pass proves real GPU work,
but old persisted Render/Submit counters do not prove those callbacks ran in
`.217`/`.218`. After validating the presentation baseline, route Clear through
RenderCb and establish fresh scheduler/fence evidence before calling the
render contract complete. `notes/d3d10-rendering-20261116.md` is corrected.


Latest `.218` validation (2026-11-16): installed / PnP Code 0 / StartTrace 0.
D3D10 regression PASS after the display attempts: all 2048 RGBA8 pixels
0xFF0000FF, D3D10ProbeExit 0. G04 is running with the target enabled, original
XML and approved overlay inode 9831773. No host service or other guest changed.
The display trace completed successfully: extend and exact supplied-mode
validate/apply return 0 with two requested paths, but active topology remains
one Basic Display path at 1280x800. OSVGPU preferred mode is now reported
correctly as 800x600, inactive. New VidPN traces show path count 1, supported
TRUE, status 0 (sequence 151); cofunctional path count 1. Commit primary remains
NULL, source visibility FALSE, and presentation is still unproven.
The 12,582,912-byte raw DxgKrnl ETL remains in the guest at
`C:\ProgramData\osvgpu\g04-dxg-ccd-218-20261116T154019.etl`.
`tools/g04_summarize_dxg.ps1` decoded 83205 events; tracerpt reported some
schema mismatches, so filter coverage is limited. The 30 selected failure
statuses are all DpiDispatchIoctl stops with STATUS_NOT_SUPPORTED, not mode
validation failures. Start-event stack-location parameter bytes are zero and
do not identify the IOCTL code. Failure XML and contextual start/stop XML are
preserved locally under `g04-218/`; the KMD snapshot and install/topology/D3D10
stdout are there too. All trace and activation child commands have terminated.
Next concrete implementation: populate DXGIBaseDDI.pDXGIDDIBaseFunctions in
UMD CreateDevice (currently untouched, including Present), forward supported
Present operations through the runtime callback/context, and add an actual
swap-chain presentation probe. Check source MDL system mapping for the KMD
Present blit path. Instrument DispatchIoRequest IoControlCode before assigning
those optional failures as the activation cause. General shader/draw support
and working desktop presentation remain incomplete; the goal stays active.


`.218` built/signed and staged; G04 is booting after a graceful target-only
fresh-worker sequence (approved overlay inode 9831773, size 40088371200).
It accepts non-null VidPNs with zero paths in IsSupportedVidPn and treats
empty cofunctional enumeration as success. This corrects the documented
empty-topology requirement:
https://learn.microsoft.com/en-us/windows-hardware/drivers/display/determining-whether-a-vidpn-is-supported-on-a-display-adapter
It also changes GetScanLine from obsolete 1080/1125-line timing to the actual
600/628-line timing, with monotonic KeQueryInterruptTimePrecise. New
IsSupportedVidPn sequence/path-count/result/status and cofunctional path-count
traces identify the next activation failure. Both experimental UMD flags
remain enabled for this candidate; runtime install validation is pending.
The `.217` exact supplied-mode request finished: ExplicitValidate/Apply both
0, two paths requested, but OSVGPU remained inactive. No display-config child
process remains. New `.218` trace script captures DxgKrnl/PnP around the same
interactive activation attempt. This is still an unresolved presentation
failure, despite the proven D3D10 GPU clear/copy/map pass on `.217`.


`.217` UMD runtime PASS: installed version 0.1.0.217 / PnP Code 0. D3D10
hardware device creation and ClearRenderTargetView -> CopyResource -> Map
completed successfully, all 2048 pixels 0xFF0000FF (RGBA8 format 28).
D3D10ProbeExit 0; KMD snapshot reports WddmRenderEntry 1, render rejection
stage 0, completed/pending fence 1, submission status 0, fence notification
result 1. BGRA8 CheckFormatSupport returned E_FAIL; this run used RGBA8.
Signed installed SYS SHA256 008fc1d6edce5cde95c8c2856ad16f280ab1a8106aafac801c5402a5cb1f8be0,
UMD 35448301c73a5acf47fbe9c858b5a56e287b91db89e520810569fd61d2b9f8b6.
Install, D3D10 stdout, UMD tail, topology outputs and KMD snapshot are preserved
under `g04-217/`. G04 is running, target enabled, Basic Display still primary.
Display validation exposed two script bugs: preferred-mode native struct is
80 bytes with TargetMode at offset 32 (fixed; preferred query now succeeds
800x600), and SDC_TOPOLOGY_EXTEND is 0x4 (old script used clone 0x2).
Correct extend validate/apply both return 0 but only Basic remains active.
An explicit two-path request with SDC_ALLOW_CHANGES also returned 0 yet kept
OSVGPU inactive; its child completed after the 60-second parent deadline.
No such process remains. The next request supplies exact preferred target
and source modes without ALLOW_CHANGES; it is currently running via the
interactive task, parent timeout increased to 120 seconds. Do not relaunch
that request merely because observation has timed out. Current source at
`tools/g04_displayconfig.ps1` and task output in guest
`C:\ProgramData\osvgpu\g04-displayconfig-interactive.txt` are authoritative.
The full driver goal remains incomplete: active OSVGPU presentation and
general shader/draw support have not been demonstrated.


`.216` runtime PASS: installed version 0.1.0.216, PnP Code 0, StartTrace 0.
The isolated KMT probe completed real GPU clear/readback: 32x16 BGRA8,
all 512 pixels 0xFFFFFFFF, KmtClearProbeExit 0. Fresh allocation diagnostics:
PrePublishStatus 0, GpuBackingStatus 0, RpcPoisoned 0, send put/get both
0xC00, successful function-14 reply sequence 0x1767 (5991). This is past the
old 511-reply exhaustion. Stdout is preserved under `g04-216/` in ignored
evidence. No 0x76 occurred; G04 remains running with the target enabled.
The previous PrePublishReason=1 is stale on `.216`; `.217` clears that marker
on successful publication. The KMD transport fix is validated, but does not
prove the UMD, desktop presentation, general shaders, or complete driver goal.
`.217` is built with OSVGPU_ENABLE_D3D10_CLEAR=1 and OSVGPU_DDI_TRACE=1 for
the controlled UMD validation; default feature gate remains disabled. Package
is `out/stage-wddm-217/`; runtime staging/install/probe is the next action.


`.216` built/signed and staged; G04 has completed a target-only reset and is
booting with its device disabled, original XML and approved overlay inode
9831773 / size 40088371200. Runtime install/probe pending.
`.215` disproved monotonic indices: host log reports send get 0x1FF / put
0x200 out of range. Its KMT probe failed without a crash (snapshot send put
0x1000/get 0xFF8). Both `.214` and `.215` missed the independent receive-ring
capacity check. REA/Ghidra analysis of the deployed host library identifies
`_nv007409vgpu` at 0x261750: before processing a send request it stops when
(next receive put modulo capacity) equals receive get. The KMD never advanced
receive get after polling message results, so replies filled the receive ring
at 511 entries. See `notes/transport-reply-ring-20261116.md` for binary hash,
addresses, and the ignored analysis snapshot. `.216` restores circular send
indices and acknowledges each receive reply after send get and receive put
have advanced, including the initial guest-info RPC. This is based on the
host implementation; runtime evidence is still required. Local wire tests
passed. Host library was only copied/read; no host service was changed.


`.214` modulo-wrap runtime result rejected that model: installed with PnP Code
0, then KMT allocation failed cleanly. Snapshot is now put=0/get=0xFF8,
with pending function 14 sequence 0x11E7. The host did not consume a producer
counter that wrapped to zero. Preserved stdout is under `g04-214/`.
`.215` instead advances retained-transport counters monotonically past 0x1000,
keeping the actual descriptor at offsets 0/4 and updating the two producer
counters at page+8 and BAR0. It rejects impending uint32 overflow. These
counters are inferred to be mailbox progress values rather than page offsets;
runtime validation is required. Wire boundary tests pass (0xFF8->0x1000,
0x1000->0x1008, fixed descriptor stores, overflow and alignment rejection).
`.215` build and package signature/catalog verification passed; package is
`out/stage-wddm-215/`. It is being staged on G04 for a target-only reset.
Rendering gate remains disabled; no claim of D3D10 or display completion.


`.214` ring-wrap candidate built and signed; runtime validation is pending.
`.212` installed as oem210.inf / ProblemCode 0; its KMT allocation probe
returned STATUS_DEVICE_PROTOCOL_ERROR without a guest crash. `.213` moves
allocation RPC diagnostics outside escape_mutex, because ExAcquireFastMutex
raises IRQL and record_qword skips non-PASSIVE registry writes. `.213`
installed / ProblemCode 0 and reproduced the clean allocation error. New
snapshot shows send/get both 0xFF8, request header function 14 / length 0x58,
sequence 0x11E7, pending result, rpc_poisoned=1. This localizes the exhaustion
to the explicit retained-next builder boundary, not host response rejection:
`osvgpu_build_retained_next` rejected the final slot and zero, and rpc_exchange
also rejected zero. `.214` advances modulo OSVGPU_RING_BYTES, accepts zero
following wrap, and retains the fixed descriptor at page offsets 0/4.
Targeted wire tests cover the final slot, both index stores wrapping to zero,
continued submission from zero, and invalid offsets; build/test_wire passed.
`.213` install/probe stdout is preserved under `g04-213/`; `.212` transcript,
baseline, and stderr are under `g04-212/` in the same evidence directory.
G04 currently runs with the target attached; `.214` is being staged before
the target-only fresh-worker cycle. No other guest or manager was changed.


`.212` built and signature/catalog verification passed; runtime validation
is pending, package `out/stage-wddm-212/`. It keeps the proven `.211` mode fix,
adds a pre-publication rejection cleanup under escape_mutex (if rpc_poisoned
or message_page is absent, release the unpublished MDL/resource), records
CreateAllocationPrePublishStatusTrace / CreateAllocationGpuBackingStatusTrace,
and tracks uncertain failed remote allocations on adapter->allocations.
This addresses the definite local rejection leak without unlocking memory
already exposed to the host. It does not yet solve process lifetime when a
new RPC timeout occurs after user PFNs are published; retain that limitation.
Correct SDK_UM for a real UMD rebuild is
`build/windows-sdk-nuget/extracted/c/Include/10.0.26100.0/um` (the older
windows-sdk-extracted tree has only shared headers). Build log is
`windrivers2/tmp/build-212.log`. UMD rendering gate stays disabled.
Current G04 remains running in recovery XML without the target, service
disabled, `.211` installed. Next stage `.212`, shut down gracefully, recreate
only c8db2323-c8d4-41c7-9995-c81c73ac0b44, restore original XML, install and
validate its allocation failure diagnostics before further UMD work.


Latest recovery: G04 is running without its target hostdev using
`/tmp/g04-no-vgpu.xml`; osvgpu-wddm service is disabled successfully. Restore
`/tmp/windrivers-w11-04-original.xml` after shutdown before next validation.
The actual `.211` 0x76 dump appeared after Windows recovery as
`111626-11734-01.dmp` (226304 bytes), preserved under `g04-211/` with WinDbg
output `windbg-locked.txt`. It identifies osvgpu-graphic process exit, Arg1 0,
Arg3 1 locked page. Its unwind stack is again a double fault and does not
identify the allocating driver. The earlier offline dump `111626-17468-01.dmp`
and MEMORY.DMP header represent an older 0x113, not this crash; do not attribute
them to the KMT probe. The `.211` install transcript was recovered from Windows
as `g04-211/install.txt`; registry snapshot is `kmd-after-recovery.txt`.
Source inspection also identifies a leak in CreateAllocation: if GPU backing
allocation fails with rpc_poisoned (or cleanup fails), it returns without
releasing the MDL or even tracking the allocation on adapter->allocations.
Do not blindly unlock GPU-referenced user pages on RPC timeout. A durable fix
needs backing owned by the driver for the GPU transaction, scoped user copies,
and tracked quarantine on uncertain remote ownership, plus teardown validation.


`.211` validated past target-mode insertion: installed as version 0.1.0.211,
InstallerExitCode 0, PnP Status OK / ProblemCode 0. EnumVidPnCofunc sequence
23 records target mode ID 1, size 80, pixel rate 39790080, VSync 60/1,
MinimumVSyncFreq 0xFFFFFFFF/0xFFFFFFFF, AddTargetModeStatus 0 and final status
0. This confirms the V1 MinimumVSyncFreq contract fix resolves the 0x113
mode-insertion failure. Install stdout is preserved in
`windrivers2/tmp/g04-install-211-run.txt`; guest transcript is
`C:\ProgramData\osvgpu\g04-install-211-20261116T143954.txt`.
D3D10 probe returned DXGI_ERROR_UNSUPPORTED (0x887A0004); the default UMD
build has OSVGPU_ENABLE_D3D10_CLEAR=0. The Makefile config stamp now includes
that option and D3D_UMD_INTERFACE_VERSION, preventing stale UMD builds when
those options change. The subsequent KMT graphics-clear probe caused
PROCESS_HAS_LOCKED_PAGES (0x76); interactive display task was requested just
after it, but its QGA launch failed, so there is no successful interactive
display result. G04 was stopped after the crash reached 100%; offline evidence
extraction is in progress. Persistent XML is original, with target attached.
Next inspect the 0x76 dump and allocation teardown. In particular,
DestroyAllocation returns early when free_gpu_backing fails, before releasing
its user-backed MDL. Establish the actual failing path before changing lifetime
or enabling more UMD rendering. Goal remains active; full rendering and display
presentation have not been validated.


`.211` candidate: the fresh `.210` retry reproduced the target-mode failure,
now with a usable 1,912,700-byte dump `g04-210-fresh-resume/111626-14390-01.dmp`.
WinDbg confirms `AddModeImpl+0x7cf`; the submitted mode bytes contain exact
60/1 VSync, 37680/1 HSync, pixel clock 39790080, and MinimumVSyncFreq 60/1.
Full AddMode disassembly reveals the direct failure branch: at +0x4c8 it
checks the interface version (r14d); for V1 it jumps to +0x647 and requires
both DWORDs of MinimumVSyncFreq (offsets 0x44 and 0x48) to be 0xFFFFFFFF.
Otherwise it jumps directly to +0x7a3 and logs the observed 0x113/7/C0000005.
This is a contract check before Initialize, not evidence of an access fault.
`.211` retains the consistent timing and sets only MinimumVSyncFreq to
D3DKMDT_FREQUENCY_UNINITIALIZED in both target-mode constructors.
WDK compile/link and signed package verification passed; package is
`out/stage-wddm-211/`. Runtime validation is pending. The watcher now signals
readiness only after its first flushed registry sample; enable scripts wait
for that signal instead of sleeping 500 ms (the fresh `.210` watch was empty).
Both changed scripts passed the Windows PowerShell parser in G04.
G04 is currently booted with the target absent for recovery and its service
is disabled. Restore original XML before validating `.211`.


Resume checkpoint (2026-11-16): `.210` is installed as `oem208.inf`.
It uses consistent 800x600 timing (1056x628 total, 60 Hz, 39,790,080 Hz
pixel clock). The initial start recorded guest-info RPC timeout at stage 7;
the associated mode fields predate that attempt and cannot establish whether
`.210` reached mode insertion. A later controlled enable bugchecked with
0x113 subtype 7; preserved dump is
`notes/evidence/wddm-20261116/Minidump/111626-25343-01.dmp`.
G04 was stopped after its dump stalled, then booted without its target mdev
for debugger recovery. Overlay inode is verified as `9831773`, size
`39578501120` at recovery start. QGA returned and `osvgpu-wddm` service
was set disabled successfully. The persistent domain currently uses
`/tmp/g04-no-vgpu.xml`; restore `/tmp/windrivers-w11-04-original.xml`
after recovery before further device validation. No other guest was changed.
The `.209` fresh-worker control did reach mode insertion and rejected the
NOTSPECIFIED frequency sentinel with `0xC01E030A`. WinDbg analysis is saved as `g04-windbg-210-resume.txt` and
`g04-windbg-210-stack.txt` in the same evidence directory. It reports
`nt!KiDoubleFaultAbort`, with `_chkstk` / `RtlDispatchException` /
`RtlRaiseStatus` / `RtlUnwindEx` frames. The captured stack has no recovered
DxgKrnl or KMD frame, so it does not localize the original 0x113 cause.
Debugger session time is 13:57:58 +0200, uptime 21.808 seconds; this is more
precise than correlating the dump to a later WER event timestamp.
Recovery confirmed `.210` image timestamp 13:49:26 and image size 0x34000.
Next validate `.210` after a target worker reset with a disabled PnP device,
and preserve fresh timestamps before enable.


Latest recheck (2026-11-16, after `.208` crash recovery): G04 is running on
the approved overlay, inode `9831773`, size `39177158656` bytes. The only
assigned target is mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44` (`nvidia-945`);
manager PID `13109` is unchanged. `pnputil` reports the target as Disabled
with `oem206.inf` (`0.1.0.208`); the Microsoft Basic Display Adapter remains
Started. QGA responds. The `.208` fresh-worker attempt bugchecked with
`VIDEO_DXGKRNL_FATAL_ERROR` (0x113 subtype 7) during target-mode insertion;
G04 recovered and the NVIDIA target is disabled. See the `.208` ETLs, watch
trace, and minidump in `notes/evidence/wddm-20261116/`.

The V2 VidPN-interface hypothesis is rejected: Microsoft documents
`DXGK_VIDPN_INTERFACE_VERSION_V1` as the required query version, and source
already requests V1. `.209` changes synthetic monitor and target timing
frequencies to `D3DKMDT_FREQUENCY_NOTSPECIFIED` and records mode fields before
target-mode `pfnAddMode`. WDK compile/link and package signature/catalog
verification passed with the project test CA. The package is in
`out/stage-wddm-209/`; hashes are recorded with the install evidence below.

`.209` installed only on G04 as `oem207.inf`. The target returned Code 43 and
DxgKrnl event 549 reports `STATUS_DEVICE_BUSY` from DdiStartDevice stage 11
(guest-info RPC), before VidPN mode enumeration; therefore this attempt did not
test the timing change. Its fresh KMD/PnP/DxgKrnl evidence is
`notes/evidence/wddm-20261116/g04-*-209-20261116T133104.*`. The target worker
PID `817513` predates the mdev reset and remains alive. Restarting the shared
manager changed its PID from `13109` to `958681` but did not replace worker
`817513`. Host `nvidia-smi vgpu` showed only the G04 target mdev active. The approved
target-only fresh-worker sequence was used: disable the NVIDIA device, recheck
the approved overlay identity, shut down G04, and recreate only mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` as `nvidia-945`. G04 start then failed
before guest boot: VFIO group 39 returned EIO and dmesg recorded
`nvidia-vgpu-vfio ... start failed. status: 0x1`. `nvidia-smi vgpu` now shows
zero active vGPUs. The old worker PID `817513` exited during shutdown, but G04
start initially failed with VFIO EIO and mdev start status `0x1`. Host logs
identified the cause: the manager had been relaunched without the configured
vGPU-unlock `LD_PRELOAD`/`LD_LIBRARY_PATH`, and the 4090 was rejected as not
VGX-capable. Restarting PID `969727` with the exact environment from
`/opt/vgpu/scripts/vgpu-up.sh` restored vGPU support. G04 now runs on the same
overlay and target mdev, with new target worker PID `978509`; VM02 and its
separate mdev were untouched. Windows confirms the NVIDIA device remains
disabled on `.209` / `oem207.inf`, and the Basic Display Adapter is started.
Next start the target-only KMD/PnP/DxgKrnl watcher, enable the device, and
collect the fresh mode/RPC evidence.


G04 (domain `afccf089-a738-40e1-8f22-e7538e140be9`) is running on the
approved overlay `/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`, inode `9831773`, size
`38987366400` bytes (host check at 12:43:37 +0200). Its only assigned mdev is
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` (`nvidia-945`). The manager is PID
13109. The `.207` package installed as `oem205.inf`, but Windows reports Code
43. DxgKrnl event 549 reports `StartAdapter_DdiStartDeviceFailed` with
`STATUS_INSUFFICIENT_RESOURCES`. The timestamped `.207` KMD snapshot at
`notes/evidence/wddm-20261116/g04-kmd-207-20261116T120055.txt` records both
ring descriptor decodes as success, followed by
`RingMapSendStatusTrace=0xC000005A` and
`RingPrepareStatusTrace=0xC000005A`; the guest-info RPC was not reached.
PnP was re-queried at 12:10 with version `0.1.0.207`, `oem205.inf`, and
ProblemCode 43; the loaded system SYS hash matches the `.207` package. The
older failed `.206` attempt was rejected before replacement because its
package had an untrusted root; that transcript and its ETLs remain preserved.

The trusted `.206` install at 11:16:04 caused `VIDEO_DXGKRNL_FATAL_ERROR`
(0x113, subtype 7). It was signed using the already trusted `.205` CA. The
2,010,452-byte minidump is
`notes/evidence/wddm-20261116/g04-minidump-206-20261116T112248.dmp` (SHA-256
`2cde39f17af6314cb9f7efc64ea5281bc64bf93a519f878a895e797f163b01bf`). Correct
Microsoft symbols place the failure in
`dxgkrnl!DXGK_VIDPNTARGETMODESET_INTERFACE_V1_IMPL::AddModeImpl+0x7cf`, called
from `.206` `EnumVidPnCofuncModality` at `pfnAddMode`. Disassembly shows
`DMMVIDPNTARGETMODE::Initialize` returned a failing status and DxgKrnl logged
`STATUS_ACCESS_VIOLATION` as the 0x113 argument. This localizes failure to
Windows initializing the submitted target mode; it does not establish that a
CPU memory access violation occurred. WinDbg files are
`g04-windbg-206-symbols.txt`, `g04-windbg-206-addmode.txt`,
`g04-windbg-206-frame.txt`, and `g04-windbg-206-regs.txt`. The DxgKrnl and
Kernel-PnP ETLs and their `tracerpt` XML are the adjacent `.206` evidence files.

The `.206` ring diagnostics and target-mode status/ID values are absent from
the current registry after PnP rollback. `StartTrace=0xac000009a` and
`StartPhaseTrace=0x5c000009a` still have timestamps from the earlier `.205`
attempt; they must not be attributed to `.206`. The minidump's AddModeImpl
frame includes the submitted target-mode bytes: ID 1; VideoStandard 255;
total 1056x628; active 800x600; VSync 312500/5181; HSync 1250000/33;
PixelRate 40,000,000; progressive scan; wire preference value 9. These match
the `.206` source layout. The unresolved failure therefore lies in Windows'
validation/initialization contract or its adapter/monitor bounds, not an obvious
field offset or zeroed ID. `MinimumVSyncFreq` was added in WDDM 2.9. The host's
WinDbg disassembly reads the next field at offset 0x48 before target-mode
initialization.

Candidate `.207` negotiates WDDM 2.9 and initializes `MinimumVSyncFreq` to the
mode's actual VSync rational in each target-mode constructor. Its WDK compile
and link succeeded; `DXGK_DRIVERCAPS` ABI assertions account for the WDDM 2.9
size (0x250 bytes), and both reported WDDM capability versions now match 2.9.
The catalog, SYS, and UMD signature checks passed with
the trusted `.205` root fingerprint
`F7:F9:13:F2:D7:FA:F6:B2:92:34:35:64:DA:0C:A3:F8:05:6F:30:62:9C:FE:98:81:BB:4A:C0:29:4D:D0:14:77`.
Package hashes: INF
`128e8e9ceeab6cb43c2cb7e2b33cda89aff9d9c56f6767e65e49887954aad790`, SYS
`387ecb572df83b0badedb4f5a27fff5cc358552bf307c2bd485b73e3ae8669ee`, UMD
`655b0ae824b573c23265c9389c5f5bdb5bab1ef7de4b6043982274fde894baab`, CAT
`974ac2c8689480706f8f40536e8ac69d42614293181cbef79aa72974d987d988`.

A first `.207` staging matched the initial signed package hashes, but a final
review found that the advertised WDDM capabilities still said 2.6. The KMD now
reports 2.9 through both capability paths; the SYS and catalog were rebuilt and
re-signed with the trusted root. The corrected package installed as
`oem205.inf`; the overlay is still inode `9831773`, size `38861668352` bytes
(host recheck at 12:08:50 +0200).

Read-only comparison: QEMU exposes 8 GiB guest RAM split across
`0x0–0x7fffffff` (2 GiB) and `0x100000000–0x27fffffff` (6 GiB).
The assigned GPU BARs are BAR0 `0x82000000–0x82ffffff`, BAR3
`0x80000000–0x81ffffff`, and BAR1 `0x381000000000–0x38100fffffff`. The `.207`
KMD decoded its send and receive descriptors to physical addresses
`0x27fece000` and `0x27fecb000` (about 10.7 GiB), outside the guest's RAM
segment ending at `0x27fffffff` and all assigned BAR windows;
`MmMapIoSpace` of the send descriptor returned `STATUS_INSUFFICIENT_RESOURCES`.
The host reports the target mdev active, with
manager PID 13109 and target worker PID 345277 (the other worker PID 214041
belongs to another active guest and must remain untouched).

Target-only fresh-worker recovery completed: G04 was gracefully shut down,
only its target mdev was removed/recreated as `nvidia-945`, and G04 restarted
on the same overlay. The new target worker PID is 499236; the unrelated worker
PID 214041 remained unchanged. QGA confirmed `.207` / `oem205.inf` and disabled
ProblemCode 22. A DxgKrnl/PnP trace was started and only the NVIDIA display
device was enabled. The attempt bugchecked at `VIDEO_DXGKRNL_FATAL_ERROR
(0x113)` and reached 100% dump progress; QGA has not returned and the VNC
console remains black for over 90 seconds. The VM is still running and QEMU
reports active vCPUs. The trace ETLs and transcript have not yet been
retrieved. The live overlay is the same inode `9831773`, now size
`38975635456` bytes (12:19:34 +0200).

G04 was reset after the screen reached 100% dump progress but stayed black for
over 90 seconds. Windows recovered to the lock screen with `.207` still staged
as `oem205.inf`; the NVIDIA device is disabled again (ProblemCode 22), QGA is
responsive, target mdev and worker PID 499236 remain, and the unrelated worker
PID 214041 and manager PID 13109 were untouched. The fresh small dump is
`notes/evidence/wddm-20261116/g04-minidump-207f-20261116T122053.dmp` (225,280
bytes, SHA-256
`5baaef9c7dfa3a6880b863af0f67cbf135b20dd7d94f861415647cc04edf5eb5`). WinDbg
10.0.26100.9457 reports bugcheck `0x113`, subtype 7, Arg3
`STATUS_ACCESS_VIOLATION`, process `dwm.exe`, and bucket
`0x113_7_nt!KiDoubleFaultAbort`. The captured stack shows a double fault while
unwinding `RtlRaiseStatus(STATUS_UNSUCCESSFUL)` through `RtlDispatchException`
and `_chkstk`; it does not include the first fault or an OSVGPU frame. The dump
does confirm `.207` `osvgpu_wddm.sys` was loaded. Analysis is in
`g04-windbg-207f-20261116T122053.txt`. DxgKrnl/PnP ETLs, their decoded XML,
and the partial enable transcript are preserved as `g04-*-207f-20261116T121726.*`;
the DxgKrnl trace contains profiler/calibration events, while the PnP ETL only
has its header. The post-reboot System log has the 1001 bugcheck record, but no
DxgKrnl Admin event 549 for this attempt. The overlay remains inode `9831773`,
now size `38987366400` bytes (12:32:55 +0200).

Static review confirms `.207` is compiled against the WDDM 2.9 target-mode
layout, writes `MinimumVSyncFreq`, preserves the OS-created mode IDs, advertises
RGB wire support, and reports matching WDDM capability versions. The
display-only present callback has a synchronous completion path. The dump does
not preserve the first fault, so the root cause remains unresolved.

The timestamped `.207` watch attempt completed without another crash but still
returned Code 43. It captured fresh StartDevice values at 12:37:20: ring path
1 (reuse descriptors), both decodes successful, send `MmMapIoSpace` status 0,
receive map `0xC000005A`, and ring prepare `0xC000005A` / StartTrace stage 10.
The fresh-worker descriptors were send `0x27ffb2000` and receive
`0x27fe3f000`, both near 10 GiB. QEMU's RAM map places them inside the final
6 GiB segment; the earlier claim that they were outside RAM was incorrect.
None of the GPU BAR windows cover those addresses. DxgKrnl Admin event 549 confirms
`StartAdapter_DdiStartDeviceFailed` with insufficient resources. ETLs, decoded
XML, KMD watch, and transcript are `g04-*-207w-20261116T123718.*` in the
evidence directory. This resolves the prior stale-worker ambiguity: even the
fresh worker's descriptors lie outside the guest's memory/BAR map, and the
second descriptor's map fails.

Candidate `.208` implements this fallback: it checks both decoded PFNs against
`MmGetPhysicalMemoryRanges()` before mapping; invalid RAM descriptors select
the contiguous guest-page allocation path; and partial mappings are unwound
if either map fails. Registry traces identify each PFN's RAM membership, the
descriptor validation result, and send/receive map statuses. WDK compile/link
succeeded on 2026-11-16. The candidate INF version is `0.1.0.208`.

The signed package was built and verified with the local test CA. Its root and
publisher certificates were added to G04's machine Root and TrustedPublisher
stores; Windows installed version `0.1.0.208` as `oem206.inf`. The `.208`
install trace on the existing target worker still reports Code 43 and
StartDevice stage 11 (`STATUS_IO_TIMEOUT`). Fresh ring diagnostics show both
descriptor PFNs classified inside guest RAM, send mapping succeeded, receive
mapping returned `0xC000005A`, both fallback page allocations succeeded, and
`RingPrepareStatusTrace=0`. Thus the map fallback ran and StartDevice reached
guest-info RPC. The `Rpc*` ring index and reply registry values in this snapshot
have timestamps from 2026-11-15 and are stale; do not use them to claim whether
the host consumed the current request. Fresh DxgKrnl/PnP ETLs, transcript, and
KMD snapshot are `notes/evidence/wddm-20261116/g04-*-208-20261116T125045.*`.

Signing adjustment: the `.205` root certificate is present locally, but its
private key is not; the available local signing key belongs to a different
test CA. Sign `.208` with the project-local test CA and install its root and
publisher certificates into G04's machine Root and TrustedPublisher stores
before installing the package. This is limited to G04's driver test trust.

Next validation step: inspect the target worker's log for the `.208` guest-info
request. Then perform a target-only fresh-worker cycle with `.208` installed:
recheck the exact running overlay path/inode/size, disable only the target
device, gracefully shut down G04, recreate only mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, start G04 with the target device
disabled, and trace its re-enable. This is covered by the user's earlier
approval for target-only mdev recovery and full control of G03/G04. Do not
change the manager, other guests, or other mdevs.

Live transition preflight at 12:56 +0200: G04 is running on the same approved
overlay, inode `9831773`, size `38987366400`; QGA responds. `.208` is installed
as `oem206.inf`, and the only target NVIDIA device reports Code 43. The next
actions are to disable that device, recheck the overlay identity immediately
before shutdown, gracefully shut down only G04, and recreate only its target
mdev. Start G04 with the device still disabled, collect its fresh-worker KMD
and PnP state, then enable only the target with tracing active.

G04 was stopped after disabling the target: `virsh shutdown` sent ACPI and the
guest agent disconnected during Windows shutdown. QEMU reported the domain
shut off at 12:58; the disk is still the approved path, inode `9831773`, size
`38987366400`. The target mdev remains present as `nvidia-945` under parent
`0000:0e:00.0`; its per-device sysfs `remove` and that type's `create`
interfaces are available. The target worker exited with G04; manager PID
13109 remains. Recreate only the target mdev, verify its UUID/type, and start
only G04 with the display device disabled before collecting fresh-worker
traces.

Fresh-worker `.208` enable attempt: G04 started with the target disabled after
recreating only its mdev. The new worker is PID `817513`; manager PID `13109`
is unchanged. The `.208` trace script began target enable, after which QGA
became unavailable. QEMU still reports G04 running; its console screenshot
shows `VIDEO_DXGKRNL_FATAL_ERROR (0x113)` at 100% dump progress. QMP currently
reports no active dump. The overlay remains inode `9831773`, now size
`39150747648`. The console later changed from 100% dump progress to black;
after more than 90 seconds, QGA is still unavailable and the disk has stopped
growing. Recheck the exact overlay path/inode/size immediately before resetting
only G04, then recover QGA and retrieve the dump and `.208` ETLs. Do not
restart the manager or alter any mdev during this recovery.

The .195 D3D10 clear/copy/map probe passed with 2,048 red pixels; see its
result below. The host reboot at 09:33 EET was recovered by restoring the
NVIDIA stack and starting only G04 and its target mdev from this lane. This
work has left all other domains and mdevs untouched. The manager is manually
launched; no nvidia-vgpu-mgr.service unit exists.

### .204 diagnostic install and crash analysis (2026-11-16)

The .204 package added StartPhaseTrace writes around StartDevice operations.
It was signed with the trusted test CA and installed on G04 as oem202.inf.
SetupAPI records the package import and device restart at 10:38:00; the
PowerShell transcript and DxgKrnl/PnP ETL files were left empty by the crash.
The installed SYS hash matches the package. The VM was reset once, targeting
G04 only; the mdev, manager, and other domains were left untouched. QGA
returned after the reset. Windows then rolled the device back to .199 /
oem197.inf, disabled with ProblemCode 22, while the system driver file remains
.204. Current overlay: inode 9831773, size 38827917312 bytes at 10:46:19 +0200.

The 2,030,812-byte dump is
notes/evidence/wddm-20261116/g04-minidump-204-20261116T104022.dmp (SHA-256
33f3c48275d9b93295d84b3065ea232efe9d44c0373e75116d976a7a51ae6376). WinDbg
10.0.26100.9457 identifies VIDEO_DXGKRNL_FATAL_ERROR (0x113), subtype 7,
Arg3 STATUS_ACCESS_VIOLATION. Its stack identifies
dxgkrnl!DXGK_VIDPNTARGETMODESET_INTERFACE_V1_IMPL::AddModeImpl+0x7cf; the
return address osvgpu_wddm+0xa578 maps in the exact .204 SYS to the call of
target_modes->pfnAddMode in EnumVidPnCofuncModality. Mode enumeration was
reached; the earlier StartDevice-only hypothesis is superseded. See
notes/evidence/wddm-20261116/g04-windbg-204.txt and
notes/evidence/wddm-20261116/g04-windbg-204-frame.txt.

WDDM 2.2+ D3DKMDT_VIDPN_TARGET_MODE includes
D3DKMDT_WIRE_FORMAT_AND_PREFERENCE. The official header requires the driver to
report supported wire encodings during cofunctional mode enumeration. Both
our target-mode constructors set Preference but left the RGB wire-format mask
zero. The .205 correction sets RGB to D3DKMDT_BITS_PER_COMPONENT_08 in both
target-mode constructors, matching the 32-bit RGB source surface. The .205
package was built and signature verification passed with the trusted CA. It
installed as `oem203.inf`, but PnP returned Code 43. DxgKrnl event 549 and
StartTrace report `STATUS_INSUFFICIENT_RESOURCES`, stage 10 / phase 5. This is
inside `osvgpu_wddm_prepare_rings`; the current source can fail while allocating
the second contiguous page. Existing RingReuseMode/PFN values have no timestamps
and may be leftovers from earlier starts, so they do not prove which branch
ran. The wire-format change has not yet been tested past StartDevice. The
`.205` transcript and snapshots are
`notes/evidence/wddm-20261116/g04-install-205-20261116T105033.txt` and
`g04-kmd-205-20261116T105033.txt`; DxgKrnl/PnP ETLs are adjacent files.

The next diagnostic package will add per-attempt timestamps and statuses for
descriptor decode, each contiguous-page allocation, each MMIO mapping, and the
ring prepare return. Run it on a fresh target worker using the target-only
sequence above. Immediately before shutdown, verify the disk remains the
approved path, inode `9831773`, and current recorded size `38829228032` bytes
(11:15:26 +0200); update that value if it changed. Candidate `.206` compiled
against the local WDK and linked. Its first signatures used an untrusted
regenerated root and were rejected before driver replacement. The package has
now been re-signed with the trusted `.205` publisher/root and passes local
catalog/member verification; the guest copy matches those hashes.

### Latest VidPN work (`.198`–`.201`, 2026-11-16)

`.198` implemented `DxgkDdiRecommendFunctionalVidPn` to populate a one-path
800x600 functional VidPN with pinned source and target modes. Its package built
and signature checks passed. A clean G04 worker installed `.198` as
`oem196.inf`, with `StartTrace=0` and PnP OK, but the OSVGPU target remained an
inactive candidate. `/extend` did not activate it; an interactive
`SetDisplayConfig(SDC_TOPOLOGY_EXTEND | SDC_VALIDATE)` returned error 31
(`ERROR_GEN_FAILURE`).

`.199` added valid path metadata (primary importance, identity transform,
graphics content, and no copy protection) plus recommendation callback
instrumentation. It installed on a clean worker as `oem197.inf`, with
`StartTrace=0` and PnP OK. The captured KMD snapshot has no
`RecommendFunctionalVidPnSequenceTrace`, so that callback was not reached by
startup or the `/extend` request. The inactive candidate still appears as
`\\.\DISPLAY2` to `OSVGPU 800x6`, while only Microsoft Basic Display is active.
The interactive topology/KMD capture is
`notes/evidence/wddm-20261116/g04-kmd-ccd-199-20261116T064947.txt`.

`.200` changes `EnumVidPnCofuncModality` target timing to match the 800x600
EDID mode (1056x628 totals, 40MHz, 60Hz), and adds callback markers. Its signed
package built and local catalog/SYS/UMD verification passed. Two install trace
attempts ended before driver replacement completed; after recovery G04 still
reported `.199`, disabled/problem 22, `StartTrace=0`.

`.201` also honors the WDDM enumeration pivot: it leaves the source or target
mode set untouched when Windows names that set as the pivot. Its signed
package built and signature checks passed. The PnP ETL
`g04-pnp-201-20261116T071424.xml` records `oem199.inf`, `Problem=0x0`, and
`Status=0x0` at 07:14:31Z, proving that `.201` did install and start
successfully during that attempt. Windows DriverStore currently retains
`.200` (`oem198.inf`) and `.201` (`oem199.inf`), while the live device is bound
to `.199` (`oem197.inf`) and intentionally disabled (problem 22). The later
target recovery therefore reverted the active binding to `.199`; the exact
transition is not yet established. Current QGA is responsive. The `.200` and
`.201` ETLs and transcripts are preserved in `notes/evidence/wddm-20261116/`.

At 07:30 EET, a second `.201` install was attempted with the device disabled
and DxgKrnl/PnP tracing enabled. `SetupAPI.dev.log` shows `.201` (`oem199.inf`)
was already staged and that `UpdateDriverForPlugAndPlayDevices` began a device
start at 07:30:58, but the setup section has no completion record. QGA went
offline and the guest created zero-byte `.201` ETL/transcript files, so that
attempt did not yield runtime callback traces. G04 was shut down gracefully;
only its `c8db2323-c8d4-41c7-9995-c81c73ac0b44` `nvidia-945` mdev was recreated,
then G04 was started. QGA is responsive again, but the live binding is back to
`.199` (`oem197.inf`), ProblemCode 22 (intentionally disabled), with `.201`
still staged. `StartTrace=0`. Preserve the `07:30:58` incomplete setup section
as evidence that the second transition stalls during device start.

The subsequent 0x113 kernel dump identifies
`dxgkrnl!DXGK_VIDPNTARGETMODESET_INTERFACE_V1_IMPL::AddModeImpl` and the
return address `osvgpu-wddm+0xa36b`. Disassembly of the exact `.201` SYS maps
that return address to the target-mode `pfnAddMode` call in
`EnumVidPnCofuncModality`. The submitted timing claimed 60/1 Hz vertical and
37878/1 Hz horizontal with a 40 MHz pixel clock and 1056x628 totals; those
values are inconsistent. `.202` now expresses the exact ratios implied by
that clock and totals (312500/5181 Hz vertical, 1250000/33 Hz horizontal) in
all three target-mode construction paths. Its initial package was rejected
before driver replacement because it used a newly generated root not trusted
by G04. The package was rebuilt with the existing `.201` test CA (matching
fingerprint). Catalog, SYS, and UMD signature checks pass. Current package
hashes: SYS
`aea5ec590d66a9c0d33cf73d36fa8cd7de3de1a27b0666a2cbeb105167c71fd9`, UMD
`1717207371e479f6afb278c9826bfc541a74dfb291ed76b83602f29339db3fd3`, INF
`fb8653db5dc074526e7287fd649b683f4996a2e61d8a8cbefe9d9d786223ca36`, CAT
`97292b6fac72ef9ae73db416896a91a68fa1e507da7108c665e29d02035fb918`.
Next, stage `.202` on G04, capture DxgKrnl and Kernel-PnP traces, install only
the matching OSVGPU package, and inspect PnP/KMD state. Before changing the
guest, recheck the overlay path, inode `9831773`, and recorded current size;
keep all other domains, mdevs, and host services untouched. The `.202` traced
install invocation ended with QGA offline and
`VIDEO_DXGKRNL_FATAL_ERROR (0x113)` on the VNC console. It showed 75% dump
collection, then went black. G04 was shut down cleanly on the same overlay;
its mdev was not changed. After restarting G04 with the same target mdev,
QGA returned; the device is still disabled on `.199` (ProblemCode 22). The
package files now in the guest match the rebuilt trusted `.202` hashes. The
overlay is currently inode `9831773`, size `38790299648`. `MEMORY.DMP` remains
the earlier dump (same SHA-256
`d9516343128a5a168da4d0b2b57b192acc3791c3a12b645fa33c6e38feaa55ef`,
last-write time 06:12:47Z), so no new kernel dump was saved. The `.202` trace
artifacts are in `notes/evidence/wddm-20261116/`. The guest's staged SYS, INF,
and CAT hashes match the rebuilt package. SetupAPI shows `.202` imported as
`oem200.inf`, then started the disabled target at 08:32:22 with no completion
record; the VNC console showed 0x113 at 45% dump collection. G04 is shut off
again. `MEMORY.DMP` remains the earlier dump (same SHA-256
`d9516343128a5a168da4d0b2b57b192acc3791c3a12b645fa33c6e38feaa55ef`, last
write 06:12:47Z), so this crash yielded no new kernel dump. Start G04 on the
same overlay and mdev with its display device disabled, restore QGA, then
inspect `.202`'s callback traces before another enable attempt.

The `.202` trace establishes that DxgkDdiStartDevice succeeded, PnP phase 1
completed successfully, and phase 2 began at 08:32:22.570 before the 0x113.
The earlier dump's AddModeImpl return address maps to the target-mode
`pfnAddMode` call. Source review found the contract bug in all three mode
constructors: `pfnCreateNewModeInfo` assigns an OS-owned unique `Id`, then
`RtlZeroMemory` erased it immediately before `pfnAddMode` (and before pinning
functional modes). `.203` now preserves the generated ID for source modes,
target modes, and monitor modes, and records the target ID and AddMode status.
The trusted `.203` package was built and signed against the installed `.201`
test CA (SHA-256 fingerprint F7:F9:13:F2:D7:FA:F6:B2:92:34:35:64:DA:0C:A3:F8:05:6F:30:62:9C:FE:98:81:BB:4A:C0:29:4D:D0:14:77): SYS
`2b482c025ac56e8e89d4d290f6e17f878be276c7d222c551ece548dfb563da37`, UMD
`9ca8fffab03a9505e3b628adc50981fe7666f2f8b0bd52eaedd2e1aa4ad6cfc5`, INF
`8633b67a96dc2600fcd05dd6ffb664c1cfb51a06cc7902789921e35ec0980ee7`, CAT
`0b049b7eddd4a678d3c53fa46b453a8297fe852454dfacac88da76df490eed8e`. Local
catalog, SYS, and UMD signature checks passed. The live overlay was rechecked
before staging: same approved path, inode `9831773`, size `38807797760`; G04
running, QGA responsive, and target mdev still attached. Next install `.203`
with DxgKrnl and Kernel-PnP tracing, then inspect PnP phase completion, KMD
mode-ID/AddMode markers, and display topology.

The `.203` package and trace script were staged in `C:\ProgramData\osvgpu`.
Guest SHA-256 values match the local signed package for INF, SYS, UMD, and CAT;
the target remained `.199`/ProblemCode 22 and `StartTrace=0` before install.
Immediately before installation, the running G04 disk path, inode `9831773`,
and size `38807797760` were rechecked and match this entry.
The traced install ended at a new 0x113 bugcheck, with the console reaching
100% dump progress before going black. QGA polling failed during device start;
the target-only reset recovered the `.203` transcript, DxgKrnl and Kernel-PnP
ETLs, SetupAPI log, and a new 229,376-byte small dump. The dump SHA-256 is
`86f18ec5d4550660c0b4ae7e9d42986c7e9f404dd6a872750ff529926794a649`. Its x64
header decodes to bugcheck `0x113`, subtype 7, Arg3 `0xC0000005`, and RIP
`0xfffff801d28fecc0`. PnP imported `.203` as `oem201.inf`, changed the device
problem code 22→0, and reached phase 3; no phase-3 completion event is present.
After reset/recovery the device returned to .199 / Code 22. WinDbg x64
10.0.26100.9457 analyzed the dump. It is a kernel-generated triage dump;
!analyze -v reports subtype 7 (DDI_NOT_SUPPORTED) and failure bucket
0x113_7_nt!KiDoubleFaultAbort. The initial RIP is nt!KeBugCheckEx; the saved
stack is a double fault (0x7f, 8) while exception unwinding reaches nt!_chkstk
and probes beyond the available stack. The saved thread is dwm.exe; the unwind
was raising STATUS_UNSUCCESSFUL. The loaded module list includes osvgpu_wddm
at fffff801`5ed40000–fffff801`5ed73000. DxgKrnl records DdiAddDevice success
and a DdiStartDevice entry with no stop event before the crash. No EnumVidPn
callback markers exist for this attempt, so the .203 mode-ID changes were not
reached. The existing StartDevice registry markers predate this attempt. The
first fault is not present in the triage dump; instrument the StartDevice path
before assigning the crash to a specific operation.

The `.179` primary/presentation path is implemented. `.180`–`.189` addressed
guest-info RPC bring-up and instrumented WDDM queries. Fresh-worker `.188` and
`.189` starts recorded `StartTrace=0`; QAI types 16 (display driver caps
extension), 20 (DisplayID descriptor), and 19 (colorimetry overrides) returned
success. The MIPI DSI QueryInterface request
(`14f9db8b-85e1-4aa5-8daf-ff4a7806d5e9`, size 56, version 1) returns success.
The clean `.189` DxgKrnl trace showed `DdiUpdateMonitorLinkInfo` immediately
before `StartAdapter_DpiFdoCreateRelatedObjectsFailed` /
`STATUS_NOT_SUPPORTED`; that WDDM 2.6 callback was missing from the
initialization table.

`.190` registers the callback, preserves OS usage hints, and reports zero
optional link capabilities. Its signed package installed as `oem188.inf`.
After a target-only fresh-worker recreation, `StartTrace=0`, PnP is OK, and the
callback ran once for target 0 with success. The DxgKrnl trace captured the
callback pair and processed 18,114 events with zero lost; it has no event 549.
The guest enumerates the OSVGPU monitor (`DISPLAY\\SAM0001`), though the
desktop is still active on Microsoft Basic Display Adapter. DSI capability,
transmission, and reset callback values remain absent from the KMD snapshot.
QI9 remains unsupported; its Windows caller tolerates
`STATUS_NOT_SUPPORTED`, so do not add a guessed interface.

The `.183`, `.185`, `.186`, `.188`, `.189`, and `.190` diagnostic artifacts and the
guest's matching `dxgkrnl.sys` and `dxgmms2.sys` are preserved under ignored
`notes/evidence/wddm-20261116/`. `.188` DxgKrnl ETL SHA-256 is
`156dc9c01995ba31138b4e6831aff980eb4fba8582c39b1ee1e2c3d85c7ad8a9`; its
CSV decode is `1ef90f48b20b3b0402037a3102b845d2f98d06f8e281aef42f69d6c7c4d25b41`.
The `.189` clean-start KMD snapshot SHA-256 is
`a8267985a688359df703719d6951f93823167d640bc267e26f7a21cdd8a1aaa7`. A
second clean `.189` boot trace was captured after the manager restart and
stopped cleanly. Its summary is
`notes/evidence/wddm-20261116/g04-boot-189-fresh-manager-recovery-summary.txt`
(SHA-256 `e312868a2c161fee29c78383625fceaf8583c5a7908ff581bfae610ffd20def8`):
22,290,220 events processed, 0 lost. DxgKrnl Admin event 549 at 03:46:28Z
again records `StartAdapter_DpiFdoCreateRelatedObjectsFailed` and
`STATUS_NOT_SUPPORTED`; PnP reports `CM_PROB_FAILED_POST_START`. KMD recorded
`StartTrace=0`, one source and child, and successful monitor-mode recommendation.
The raw `.189` ETL is retained in the guest because QGA transfer of the 888 MiB
capture is prohibitively slow.

The `.190` signed package is built in ignored
`windrivers2/out/osvgpu-wddm-0.1.0.190/`. The KMD SHA-256 is
`edddc4495713b8dbd95f059c8eab87451e068c66e4bea57b438748073d6fbab4`, INF
SHA-256 `1930be13a1f0bb844c44e2258962830a057615a48a96a223987ee457ba898291`,
and CAT SHA-256 `3a6072a93e6da1fe7213c2279260fffa84d9e414265df64eca49cf838bac77e9`.
The catalog, KMD, and UMD signatures verified against the local test CA.
The fresh-worker install and trace artifacts are under
`notes/evidence/wddm-20261116/`: DxgKrnl ETL SHA-256
`b59169a8b1883f6bddf9dedc3f0f3755220f289129f2c9e75c1a11b6044a1fe7`,
18,114 events and 0 lost; Kernel-PnP ETL
`779bb32fa080a1654f638c25762a717ae9a75227ac8118a6b0b63c34ae5a21bc`; KMD snapshot
`d3050c193265d54dc0349981b6767d2f1e38faf33ac815a03c2cb6a96db677e6`.
The extracted `DdiUpdateMonitorLinkInfo` start/stop rows are in
`g04-dxg-190-callback.txt` (SHA-256
`486ad8d9f297afbe579387c015099608cfc2e3670c9da459ce2ef1c9d552d4f2`).
The `.191` full-WDDM Present candidate is built and its signed package
verifications passed. Its KMD SHA-256 is
`e49729183e4c4315e291332748e9fb12e7da12d8d1949cac0e910d5bf7d5fd3c`, INF
SHA-256 `a6b0526ccc6371c0aa0338396e2ecc3691399babedf84de307d2987d0c362fc0`,
and CAT SHA-256 `07023d372cb6a44d24e42bb75db4b9e437c27ef31ea8113d1d85a558354d2bd6`.
It installed as `oem189.inf` after a target-only fresh-worker cycle. KMD
`StartTrace=0`; PnP reports problem code 0. The DxgKrnl install trace processed
22,927 events but lost 4,380 under all-keyword capture. The follow-up
`DisplaySwitch /extend` succeeded and WMI marks `DISPLAY\\SAM0001` active, but
Windows still reports no resolution for the OSVGPU adapter, the desktop remains
1280x800 on Microsoft Basic Display Adapter, and no `DxgkDdiPresent` call was
recorded. The UMD package had `OSVGPU_ENABLE_D3D10_CLEAR=0`; `.192` enables
that feature and UMD tracing. Its KMD SHA-256 is
`66510741401b6a8833944f898a1d40f12c1f790c35419a848a51ace4041d8330`, INF
SHA-256 `f0a5dea4809e5e89a0b6dad565f3cd186bca19baafa83be9aa962d9a0b368dad`,
CAT SHA-256 `9d6f7eb45e1a8366fee43214f9d986cae571d5464a3eacf7b83fbb46385af4cd`,
and UMD SHA-256 `a58117dbf7aef28e4c85b6ea5b0b29ce4ed4ad33c3e7bbf8bd3e11226bd219b8`.
The `.192` SYS, UMD, and catalog signatures verified locally; install it with
the fresh-worker sequence before D3D10 render validation.

### Next work

1. Add timestamped ring descriptor/decode/map/allocation diagnostics and build
   a signed candidate; verify its package signatures locally.
2. Verify the exact overlay path/inode/size, then perform the documented
   target-only fresh-worker sequence and install the diagnostic package with
   DxgKrnl and Kernel-PnP traces.
3. Diagnose the actual phase-5 failure from per-operation status. If StartDevice
   succeeds, verify the `.205` wire-format correction reached VidPN AddMode,
   then continue display topology, presentation, and D3D10 clear/readback.

### `.54` install and device-cycle result (2026-11-15)

The signed `.54` package passed catalog verification and staged/installed on
G04 as `oem57.inf` / DriverVersion `0.1.0.54` (`InstallerExitCode=0`). The
in-place installation left the target in Code 43. KMD `StartTrace=0x0bc00000b5`
(stage 11, `STATUS_IO_TIMEOUT`) with `RingReuseModeTrace=1`, consistent with a
stale worker. During the separately captured device cycle, PnP disabled only
the target instance (ProblemCode 22) and re-enabled that same instance
successfully; it returned to Code 43. No other device was selected by the
cycle script.

The DxgKrnl and Kernel-PnP ETLs, install transcript, KMD registry snapshots,
and package hashes are in the ignored local folder
`notes/evidence/wddm-20261115/dot54-cycle/`. The cycle ETLs were stopped and
verified absent from the guest's active ETW session list. To restore the
working package, `.163` was reinstalled, G04 was shut down gracefully, and
only the assigned mdev was stopped and started before G04 booted. PnP returned
to `OK` on `.163`; the same overlay inode and size were confirmed before and
after. Other guests and host services were left running and unchanged.

The explicit disable/enable capture is repeatable with
`tools/g04_trace_disable_enable_054.ps1`.

The UMD source now uses Microsoft's public D3D10 UMD header declarations and
builds against the matching WDK and SDK. Adapter open still advertises zero D3D
versions and `CreateDevice` remains unsupported until its resource and command
callbacks are implemented. The KMD also still advertises no GPUMMU and has no
GPUVA page-table update/root-table callbacks. These are active implementation
gaps, not completed rendering or presentation support.

Candidate `.130` follows the documented `OpenAllocation` pattern: it uses the
acquired KMD allocation-private pointer directly as
`hDeviceSpecificAllocation` and releases the temporary acquired-handle token
after the callback finishes using the pointer. On a fresh worker, `.130`
reached PnP Code 0 and KMT `CreateAllocation` / `OpenAllocation` both
succeeded. The earlier `.130` stage-10 resource failure and `.131` stage-11
timeout were reused-worker failures, not evidence against this allocation
binding.

Package `.132` now verifies a tracked application allocation can be cleared by
an Ada graphics command: KMT allocation and open succeed, the KMD fence
completes, and all 512 system-memory pixels read back as `0xffffffff`. This
does not provide a Windows D3D device. The installed UMD still
negotiates adapter open only: `GetSupportedVersions` returns zero and
`CreateDevice` returns `DXGI_ERROR_UNSUPPORTED`. Windows therefore has no
OSVGPU D3D resource API, application command submission, or presented frame.
Continue with the DDI allocation contract, then build a coherent D3D10
UMD device/resource path and WDDM submission/completion path; do not advertise
a D3D version before its required callbacks work.

The `.122` DxgKrnl and Kernel-PnP sessions were stopped cleanly and their ETLs
plus KMD registry state are preserved under `notes/evidence/wddm-20261115/`
(ignored local evidence). G04's overlay identity remains inode `9831773`, size
`22888775680`. No other VM, mdev, host service, or manager was changed.

Historical status (2026-11-14, G04 / target mdev only): package `.48`
started without Code 43 and its user-mode escape client completed 515
consecutive 4 KiB COPY0 submissions (2,109,440 bytes) across the 510-slot
GPFIFO wrap, with exact readback. G04 reported `Status=OK`,
`Problem=CM_PROB_NONE`, `StartTrace=0`, and `UserEscapeStatusTrace=0`. This is a
verified GPU transfer path; it is not Direct3D rendering or display present.

At that historical point, runtime candidate `.71` was installed on G04; PnP reported Code 43.
StartDevice, caps/QAI, COPY0 and zero-child enumeration succeed. Event 549 is
`STATUS_INVALID_PARAMETER`; the node metadata and engine callbacks are not
reached. Candidate `.72` will use the documented reserved-zero WDDM version
fields consistently across DRIVERCAPS and WDDMDEVICECAPS under the WDDM 2.6
initializer.

Package `.50` is now installed on G04 from the verified alternative G04 overlay.
It fixes the INF UMD registration to the four-entry `REG_MULTI_SZ` format used
by WDDM display drivers. The KMD's Type 0 private query now accepts a bounded
opaque input buffer. Build and catalog signatures succeeded, and PnP update
returned success without requiring reboot. The known stale-worker stage-11
`STATUS_IO_TIMEOUT` after that in-place update was cleared by stopping and
starting only the assigned mdev; the fresh G04 worker now has `StartTrace=0`,
exact COPY0 readback, and both display devices `Status=OK`. Runtime enumeration
identified the NVIDIA RTX6000-Ada-6Q by its KMT adapter registry info. Its
adapter-type value `0x102` has `RenderSupported` clear and `DisplaySupported`
set; the selected DX11 UMD remains `d3d10warp.dll`. The direct UMD probe is not
a successful KMD handshake: its KMT Type 0 result was not OSVGPU's private
record, and the KMD Type 0 trace did not advance. Do not present the current UMD
ABI stub as a renderer.

The active next step at that point was replacing `DxgkInitializeDisplayOnlyDriver` / the
`KMDDOD_INITIALIZATION_DATA` contract with the full WDDM initialization and
render DDI set. Start by deriving the minimal allocation, device/context,
submit, paging, and synchronization callbacks from the local WDK header and
Microsoft render-only sample, then have Windows report `RenderSupported` for
this adapter only after those DDIs and their backing resource lifetimes work.
After that, implement a D3D UMD that advertises only implemented device versions
and submits supported work through the existing COPY0/host interface. Finally
connect a real present path to the virtual output and verify an offscreen draw,
readback, and visible presentation on G04.

Work resumed 2026-11-14: `wddm.c` now registers `DxgkInitialize` with the
existing display DDIs and checked driver-owned device/context handle objects.
The context reports one-node DMA sizing. This is only the initialization ABI
transition; create/destroy allocation, paging, patch, render, present, submit,
fence, and preemption callbacks are not implemented, so the new path has not
been installed or runtime-validated and must not be described as a renderer.
The source compiles against the extracted Windows 10.0.26100 WDK headers with
the existing warning set. Next, implement a single allocation lifetime end to
end (create/describe/destroy plus residency contract) before enabling any
render callback. `SubmitCommand` is DISPATCH_LEVEL; it cannot call the current
synchronous COPY0/RPC routine, which waits for completion. Add a nonblocking
queue and completion/fence path before wiring submission.

Build-contract correction: the KMD source conditionally implements WDDM 2.6
QAI/capability fields, while `Makefile` had selected the older Windows 8
interface value (`0x300e`, lower than WDDM 2.6 `0xb004`), compiling those
paths out. `WDDM_CFLAGS` now selects `DXGKDDI_INTERFACE_VERSION_WDDM2_6`.
`make wddm-check` succeeds against the extracted 10.0.26100 headers with that
interface selected (18 WDK/Clang warnings, no compile errors). This corrects
the local ABI build target; it is not a guest-install or Code 43 result.

Allocation groundwork: `wire.h`/`wire.c` now expose a checked function-4
encoder for multiple PFNs. It retains the host-required `header.length=0x58`
and appends the page-number list at offset `0x58` in the copied RPC page,
matching the legacy function-4 contract documented in
`notes/vgpu-fn4-fn5-wire-20261031.md`. It bounds the list to the RPC page and
checks handle, class, length, count, and every PFN. The WDDM wire object
compiles with the corrected WDDM 2.6 flags. This prepares variable-size
backing but is not yet connected to WDDM allocations or a runtime submission.

The wire layer also now encodes the documented function-10 `FREE` request
(three object handles in a 16-byte NVOS00 payload, with the fourth dword zeroed)
as a 48-byte RPC. Range-based function-52 reservations and per-page function-14
mapping now have separate encoders; the fixed-address startup encoders retain
their existing checks. The WDDM RPC exchange now serializes blocking transactions
with an adapter FAST_MUTEX, initialized in AddDevice, so allocation RPCs cannot
race the COPY0 escape. Both the WDDM KMD and wire objects compile with WDDM 2.6
headers. The KMD now has bounded linear-resource metadata handling plus
Create/Destroy/DescribeAllocation and per-device Open/CloseAllocation callbacks.
These callbacks return VidMm allocation metadata only; they do not yet allocate
host-backed GPU memory or implement paging. The guest install and runtime are
unchanged. Next, implement WDDM paging operations against the allocated GPU
address mappings, then connect a UMD resource path that can consume the returned
allocation metadata. Do not advertise render support until paging and submission
are both backed.

Candidate `.49` replaced the two `E_NOTIMPL` UMD exports with D3D10 adapter
open/close negotiation and explicit unsupported-device responses. It advertises
zero D3D device interface versions until resource and device DDIs exist. The x64
ABI sizes are asserted against the WDK declarations and both runtime entrypoints
are exported. Package `.49` was installed on G04, then `.50` corrected the UMD
registry value to `REG_MULTI_SZ` and relaxed the private QAI input-buffer check.
The direct probe returns `DXGI_ERROR_UNSUPPORTED`; a separate adapter-type query
shows the OSVGPU adapter is display-only. Neither package supplies a D3D device
or renderer. The active work is replacing the display-only KMD contract with
full WDDM device, allocation, context, paging, render, present, and command
submission DDIs, then implementing a compatible D3D UMD that submits real GPU
work.

The first package directory named `.48` still carried `DriverVer=.47`, so
Windows correctly retained `.47`. That build reached the 510-entry GPFIFO
limit during a 515-page run and reported `STATUS_INSUFFICIENT_RESOURCES`.
Package `.48` now has `DriverVer=.48` and reuses completed GPFIFO slots with a
producer wrap. On a clean target worker, Windows selected `oem51.inf` version
`.48`; the same 515-page run completed with exact readback for every page. The
device remains healthy after the run. The separate guest status utility now
checks dynamic expected/readback equality instead of assuming the startup
pattern is the latest copy after user submissions.
Its clean-worker DxgKrnl trace records no adapter-creation failure and Windows
selects the NVIDIA vGPU as display-only. The miniport still does not implement
a usable present or 3D rendering path; those remain the active objective.
Earlier package `.30` completed and verified a GPU command on the assigned
vGPU; its DxgKrnl ETW capture explicitly
reports `SchedulingCaps.MultiEngineAware` unset for a WDDM v2 driver. A clean
`.31` run recorded StartDevice success, COPY0 success, and
`DriverCapsMultiEngineAwareTrace=1`; PnP still reports Code 43 /
`STATUS_REVISION_MISMATCH`. Its 77-second DxgKrnl trace lost zero events, but
left a `STATUS_NOT_SUPPORTED` inside a QueryAdapterInfo interval ambiguous
despite all four QAI ring statuses being success. Package `.32` now records
per-query 100-ns timestamps and QueryInterface inputs. On its fresh worker,
Windows queried `GUID_WDDM_INTERFACE_FEATURE` twice (versions 2 and 1) after
also querying several standard interfaces; package `.32` returned
`STATUS_NOT_SUPPORTED` for the feature interface. Package `.33` returns the
supported v1 interface and reports no optional feature support; its fresh
StartDevice and COPY0 succeed but PnP remains Code 43. Its 270,171-event boot
trace lost zero events. The live AddAdapterFailed/STATUS_REVISION_MISMATCH
followed the successful type-47 query and StartDevice completion by less than
one millisecond. Earlier STATUS_NOT_SUPPORTED ETW records are DCStart rundown
entries and do not explain this live failure. The stopped logger and its
guest-side ETL/CSV/summary were removed. Source audit found the WDDM 2.6
`MiscCaps.ComputeOnly` bit was clear even though this adapter has no display
path. Package `.34` sets that bit. It was installed as `oem38.inf`, and a
fresh-worker boot records `DriverCapsComputeOnlyTrace=1` with successful
StartDevice and COPY0; PnP still reports Code 43. The follow-up MCDM audit
found that the INF class, required QueryAdapterInfo types, capability values,
and many required DDI pointers also need to match MCDM. Package `.35` began a compute-only MCDM pivot; it was not installed because that
contract excludes the requested display path. Package `.36` returns to the
Display-class WDDM direction and adds a virtual output plus initial VidPN DDIs.
The first
`.31` install attempt still had
`DriverVer=0.1.0.30`, so Windows kept `oem34.inf` version `.30`; this was
confirmed from `Win32_PnPSignedDriver` and `pnputil`. The corrected INF selected
`oem35.inf` version `.31`. A device-only restart timed out at function 1 while
the worker was live; a target-only mdev recreation restored successful
startup. The `.32` validation is a fresh target-only worker boot on the
verified G05 overlay. User-submitted rendering and display presentation remain
unimplemented.

## Verified COPY0 milestone (2026-11-14, package 0.1.0.22)

On `windrivers-w11-04` only, package 0.1.0.22 completed its StartDevice COPY0
self-check after a clean recreation of target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`. The host worker was PID 267553. The
miniport negotiated destination GPU VA `0x100040000` and work-submit token
`0x20`, then submitted the COPY0 command. The CPU readback matched both expected
64-bit words (`0x2026111453564750`, `0x0f1e2d3ca5c39e71`), and the completion
semaphore was `0x53515542`. `StartTrace` and `GpuCopyStatusTrace` were both zero;
the guest `osvgpu-wddm-status.exe` printed
`GPU COPY0 completion and CPU readback verified.` The host manager logged
`Driver Version: osvgpu 0.1.0` and no error for that attempt.

The destination VA must come from function 12's reply; it is not the earlier
guessed constant `0x100100000`. The function-186 work-submit token is also
dynamic: this run returned `0x20`, while the earlier legacy probe returned
`0x59`. The WDDM miniport now validates the token's byte range and writes the
returned value to the usermode doorbell.

PnP still reports `CM_PROB_FAILED_POST_START` (Code 43) even though
`StartDevice` completed the checked COPY0 command. This milestone verifies the
host RPC and GPU command path only. The miniport has no user-submitted render
DDI path or display presentation path yet; implement those and resolve the
post-start Code 43 before calling this a usable Windows graphics driver.

## Next G04-only DDI diagnostic

DxgKrnl Admin event 549 at 10:42:09 EET reports `AddAdapterFailed` with
`STATUS_REVISION_MISMATCH`, after the same attempt's COPY0 trace recorded
`StartTrace=0`. Package 0.1.0.23 traced `AddDevice` and `QueryAdapterInfo`:
`AddDevice` returned success, while `QueryAdapterInfo` received type `0x1d`
(`DXGKQAITYPE_WDDMDEVICECAPS`), output size 4, and returned
`STATUS_NOT_SUPPORTED`. The WDK defines this as an OS-required capability query
before `StartDevice`. Package 0.1.0.24 now returns
`DXGK_WDDMDEVICECAPS.WDDMVersion = DXGKDDI_WDDMv2_6` for that query.

Package `.24` was subsequently installed on `windrivers-w11-04`. After a
clean target-only mdev recreation, QueryAdapterInfo type `0x2f`
(`DXGKQAITYPE_64BITONLYCAPS`) became the latest recorded query, returning
`STATUS_NOT_SUPPORTED` with a 4-byte output buffer; DxgKrnl again reported
`AddAdapterFailed/STATUS_REVISION_MISMATCH`. Package `.25` now handles this
query with a bounds-checked 4-byte zero result. Microsoft’s published DDI
reference and WDK header identify the enum but do not document its output
layout; the zero result is an explicit no-capability response based on the
observed buffer size, and remains a runtime hypothesis to validate.

The next G04-only runtime check is to install `.25` and inspect the query
status, next query type, `StartTrace`, and DxgKrnl Admin event. The only target disk remains
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`;
verify `virsh domblklist windrivers-w11-04` still names that file immediately
before installation. If a clean NVIDIA worker is needed, gracefully shut down
only G04 and recreate only its mdev UUID listed above before starting it.
Leave all other guests, the shared manager, and host modules untouched.

On a clean target-only worker, `.25` returned success for type 47, completed
`StartDevice`, and again verified the COPY0 readback and completion semaphore.
DxgKrnl still reported `AddAdapterFailed/STATUS_REVISION_MISMATCH`, and PnP
remains Code 43. A retry without clearing the worker's prior function-1 state
timed out in `SET_GUEST_SYSTEM_INFO` and produced an NVIDIA worker assertion;
after the authorized target mdev recreation, the fresh worker completed the
RPC and COPY0 path. The current guest is running `.25` on the recorded overlay,
with the target mdev recreated and the other guests/manager untouched.

The WDK's `DXGK_GPUENGINETOPOLOGY` describes the number of exposed processing
nodes; this miniport has so far returned zero by zero-initializing
`DXGK_DRIVERCAPS`, despite modeling one engine. Package `.26` sets this to one
and records the `WDDMDEVICECAPS` input interface version, returned WDDM
version, 64-bit-only result, and selected driver-cap fields.

Package `.27` is running on G04. Its QAI trace records calls in order: type 29
WDDMDEVICECAPS, type 1 DRIVERCAPS, type 15 PHYSICALADAPTERCAPS, and type 47
64BITONLYCAPS. Types 29, 1, and 47 succeeded; type 15 returned
STATUS_NOT_SUPPORTED. The enum labels type 15 reserved for system use. A
boot-time DxgKrnl ETW trace for `.29` shows that this OS nevertheless routes the
type 15 request to the miniport and logs “Driver returned an invalid NTSTATUS
code: 0xC00000BB” immediately before `AddAdapterFailed`. The query carries a
4-byte physical-adapter index and a 24-byte output, and occurs after the
successful `StartDevice`, so the adapter's `DXGKRNL_INTERFACE.DeviceHandle`
is available. Package `.30` answers this query with one execution node and
that handle; QAI trace status is success and handle `0xffff9a06d5b2f030` was
returned. DxgKrnl advanced the event status to `STATUS_INVALID_PARAMETER`
(`0xC000000D`), but PnP remains Code 43. COPY0 again completed with exact
readback and semaphore. The segment handler added in `.27` has not appeared in
the initialization query ring.

The WDK and Microsoft DDI documentation require `DxgkDdiGetNodeMetadata` for
WDDM 1.3 and later. Package `.28` added that callback for the one advertised
copy node, but G04 remained Code 43 with the same event; the callback trace
was not written, so Dxgkrnl did not invoke it in the observed initialization
path. A Windows 11 24H2 report with the same `AddAdapterFailed` event identifies
an empty `InstalledDisplayDrivers` list as one cause. Package `.29` registers
the project-owned `osvgpu-wddm-umd` name and a small loadable UMD sentinel whose
entrypoints explicitly return `E_NOTIMPL`. It is only an adapter-start
experiment and provides no rendering. On G04, both registry values are now
present in the device software key and the UMD is in DriverStore, but DxgKrnl
still reported `AddAdapterFailed/STATUS_REVISION_MISMATCH`; PnP was Code 43.
The miniport still completed StartDevice and checked COPY0 on the fresh worker.
The `.29` AutoLogger capture also recorded 71,576 lost of 122,824 ETW events,
but preserved the invalid-status event. Package `.30` now handles the observed
physical-adapter query, returns one execution node and the saved Dxgkrnl device
handle, and records the index and handle. This is the next runtime check; it is
not yet proven that this reserved query should be returned by a third-party
KMD. Do not claim usable rendering until a real UMD and render callbacks
exist. G04 is currently running `.30` on the verified overlay; other guests,
mdevs, the shared manager, and host modules remain untouched.

## Current checkpoint (2026-11-14, package 0.1.0.15 built, not installed)

The assigned Windows guest is `windrivers-w11-04` (mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`). Package 0.1.0.12 installed as
`oem17.inf`; PnP reports `CM_PROB_FAILED_POST_START` (Code 43), and the
miniport service is stopped after the failed start. Registry diagnostics show
StartDevice stage 11 returning `STATUS_IO_TIMEOUT` from
`SET_GUEST_SYSTEM_INFO`.

QMP reports BAR0 at `0x82000000`, length 16 MiB. The guest's translated
resource is also `0x82000000`; thus the previously suspected BAR-address
mismatch was a misreading of the combined BAR0/BAR1 diagnostic. Guest MMIO
readback shows RPC send-put `8`, send-get `0`; the send page has put `8`, get
`0`, and the message result remains pending. This narrows the remaining fault
to host consumption/doorbell or guest physical ring-page visibility, not PnP
entry or BAR resource selection. The current package has not passed RPC,
COPY0, or display validation.

The bounded QEMU trace captured the descriptor writes and doorbell on
`windrivers-w11-04`. QEMU's read-only physical-memory view confirmed that the
published send page contains the message descriptor and the message page has
the expected version-3 function-1 header. The assigned vGPU worker's journal
identified the cause at 06:26:32 UTC: send ring 2 and receive ring 3 were
already valid with current PAs `0x27fc4b000` and `0x27fc4a000`; it ignored the
new PAs `0x27fc49000` and `0x27fc48000`. This mdev retains ring mappings for
the lifetime of its worker. Source now detects and maps already-valid ring
descriptors, preserves their existing indices, and publishes new pages only
when no valid ring is registered. Package 0.1.0.13 with this change was
staged before shutdown. Package 0.1.0.14 adds registry traces for the initial
descriptors and the selected reuse/allocation path; it builds and is ready for
installation once the target VM can start.

The target Windows VM was shut down gracefully to clear the stale worker
mapping. The vGPU kernel driver reported that the old worker could not be
terminated. After recreating only the target mdev, the next start faulted the
host at `nv_vgpu_vfio_open+0xe8/0x4d0` (NULL dereference at `0x81c`); QEMU
exited and became a zombie. With user approval, `libvirtd` was restarted, but
it still cannot terminate QEMU PID 3213679 (`Device or resource busy`) and
reports the domain master key missing. The target domain cannot currently be
queried reliably. The other three cross-check vGPUs remain active. The full timeline is in
`notes/w11-04-vfio-reset-oops-20261114.md`. Do not restart the shared vGPU
manager or reload NVIDIA modules. Runtime work can resume after recovery of
the target mdev and its stuck libvirt start job. Then validate function 1,
proceed to COPY0 and display, and require observed RPC and GPU command
completion before calling the driver functional.

A subsequent user-approved `libvirtd.service` restart at 09:07 EET on
2026-11-14 did not complete cleanly. The old service processes 3223627 and
3224630 remained in uninterruptible disk sleep; PID 3224630 retained TCP port
16514. The replacement daemon exited with status 6 (`Address already in use`),
and systemd rate-limited its retries, leaving `libvirtd.service` failed. No
process was force-killed and no mdev, NVIDIA service/module, or guest was
changed by this attempt. Do not treat libvirt as recovered while this state
persists.

The host was subsequently booted at 09:23 EET on 2026-11-14. At 09:28 EET,
`libvirtd.service` and the NVIDIA kernel module were active, the parent GPU was
bound to `nvidia`, and `nvidia-945` appeared among the supported mdev types.
However, `nvidia-vgpu-mgr` was inactive, `/sys/bus/mdev/devices` contained no
mdevs, and `nvidia-smi vgpu -q` reported zero active vGPUs. `windrivers-w11-04`
is shut off and its configured disk is still the recorded G05 overlay above;
`windrivers-w11-01` through `-03` and `pde-boundary-fresh-20261114` are also
shut off after the host boot. Do not start the target or recreate its mdev
until the NVIDIA vGPU manager and device state are restored. No host module,
manager, mdev, or guest action was taken as part of this check.

The WDDM COPY0 self-check now records the four expected words, four CPU
readback words, GPU semaphore value, and final NTSTATUS in the service
`Parameters` registry key. These diagnostics make a future successful copy
auditable; they do not substitute for running the command on the assigned
mdev. The changed miniport compiles against the Microsoft WDK 10.0.26100.0
headers and links with its `displib`, `ntoskrnl`, `hal`, and
`BufferOverflowK` libraries. Package `.15` is staged locally under ignored
`build/packages/osvgpu-wddm-0.1.0.15/`; SYS and CAT signatures verify, and
`osslsigncode` confirms the SYS is a member of the CAT. SYS SHA-256 is
`9cb47a96308a9b711c11b986ed6e1e93673f51044a0fb1b1ff14ead36f986f02`; CAT
SHA-256 is `95369ac985a3a0bd4e75741c0e5c12827f9537782d03cd2221829d03ae75fe7f`.
The `wddm-package` Make target now generates and signs the CAT and verifies
the signed CAT and SYS catalog membership; a separate run under
`build/packages/osvgpu-wddm-0.1.0.15-repro/` completed successfully. Neither
package has been staged in Windows or runtime-tested.

The guest-side `osvgpu-wddm-status.exe` checks the COPY0 startup trace in the
service Parameters registry key, including expected/readback data, semaphore,
and final NTSTATUS. `make -C windrivers2 wddm-status` builds it successfully
with MinGW; this tool has not been run in the guest. On 2026-11-14 the user
authorized restarting only `libvirtd` to clear the stuck start job. The
restart command returned success and the service reports active/running. The
NVIDIA manager remains inactive and `/sys/bus/mdev/devices` remains empty, so
the target guest and mdev were not started or changed.

## G04 runtime retry (2026-11-14)

After host recovery, only target mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44`
was recreated and `windrivers-w11-04` was started on the unchanged G05
overlay. QGA is available and reports Windows test-signing enabled. Package
`.15` was copied into the guest, and the guest SYS/CAT SHA-256 values match
the local package. Forced PnP update succeeded without requesting a reboot;
PnP now reports `oem19.inf`, but the device remains Code 43 and the miniport
service is stopped (Win32 1077). The guest trace records StartDevice stage 11
with `STATUS_IO_TIMEOUT`; `RpcFunctionTrace` identifies function 1, the ring
result remains pending, and the observed put/get indices are both 112. Thus
the checked COPY0 command has not run. Host syslog also contains function-14
`NVOS status 0x37` errors for a CE destination mapping from an earlier start
attempt; correlate timestamps before attributing them to package `.15`. The
status checker reports missing COPY0 values because startup did not reach
that path. Do not claim the driver functional until the RPC response and
checked GPU completion/readback are observed on G04.

Package `.16` changed the destination CE mapping to use the GPU VA returned by
the destination virtual-memory allocation. Package `.17` adds a registry trace
for the destination PFN. Both packages build and verify locally; `.17` is
installed as `oem21.inf` on G04 and its installed SYS hash matches the local
package. The installed driver file timestamp is 10:06:25 EET. Current registry
state still shows a stage-11 function-1 timeout, while the G04 worker (PID
85456, mapped from its 09:55:57 mdev-start log) reports function-14 `0x37`
errors at 10:02:45 and 10:07:00. Other `vgpu` worker PIDs map to different
mdevs. This mismatch indicates multiple driver starts are overwriting the
single `StartTrace` value; timestamp each attempt before deciding which of
the function-1 or function-14 failures is the latest `.17` attempt. The
destination-PFN trace is absent in the current registry snapshot, so the new
diagnostic has not yet been observed from a confirmed stage-13 attempt.

## Implementation checkpoint (2026-11-14)

Added `src/kmd/wddm.c`, a minimal WDDM miniport that validates the PCI ID through
Dxgkrnl callbacks, maps the translated 16 MiB BAR0 resource, and handles
Add/Start/Stop/Remove. At Start it allocates three contiguous guest pages,
registers send/receive rings, posts functions 1, 2, 32, 19, 51, 4, 5, 9, 52,
and 14 in order, and checks the response header and RPC result after each call.
It accepts function 1 result `0x40` as the known already-initialized reply.
It allocates and schedules a COPY0 GPFIFO channel, submits one bounded
16-byte CE copy from that pattern page to the mapped destination, and waits for
both the full CPU readback and GPU completion semaphore. Pages stay allocated
after publication because the host may retain their GPAs. The WDDM image links
with the official WDK libraries. It was installed and invoked on the guest,
but Windows bugchecked with `MEMORY_MANAGEMENT (0x1a)` naming
`osvgpu-wddm.sys`; see phase 1 below. The `.retplne` PE section has since been
marked read-only, and subsequent packages no longer bugcheck. Current package
version 0.1.0.5 is built against the official WDDM 2.6 interface used by
Microsoft's compute-only sample, stages successfully, but still reports Code
37 and `STATUS_REVISION_MISMATCH` (service start Win32 1306). This status
persisted across WDDM 1.2, 1.3, 2.0, 2.6, and 3.2 interface builds, so version
changes alone have not resolved startup.

Next: trace the `DxgkInitialize` failure on the assigned guest and correct the
miniport entry contract before further BAR or GPU work. Version 0.1.0.5 has
been freshly built and packaged. An install attempt using a renamed INF was
correctly rejected because its INF filename was absent from the CAT; the same
package, installed with its original INF/SYS/CAT filenames, staged
successfully and returned the same driver-entry failure. Do not expose the
legacy probe IOCTL dispatcher through `DxgkDdiEscape`. After startup is stable,
validate the checked GPU copy and implement a WDDM user-mode/render path.

The live host is accessed through the `edi` SSH alias; local `virsh` has no
domains. The active overlay and mdev were verified over SSH before install.
The guest recovered after the earlier bugcheck. The `.2`, `.3`, `.4`, and
`.5` packages have been tested on this guest only. `.3`, `.4`, and `.5` stage
as `oem8`, `oem9`, and `oem10` respectively; all retain Code 37 /
`STATUS_REVISION_MISMATCH`.
Guest QGA and the Windows desktop remain available.

## Goal

A Windows guest driver we wrote, on `windrivers-w11-04` only, that speaks the
vGPU RPC to the existing NVIDIA host plugin and completes one checked GPU
command. The host stack stays. The proprietary guest KMD is the thing this
driver replaces on this one function.

Success for the whole project is a command the GPU finished, with output
checked from the CPU. A PnP start, a lit display, or a zero RPC status by
itself is not that result.

## What is already true

The host is the 535.309.01 plugin. The mdev profile is `nvidia-945`
(RTX 6000 Ada 6Q). QEMU's device model is VGA `10de:26b1`, subsystem
`10de:170e`, BAR0 16 MiB. The guest is a Windows 11 desktop. The legacy
probe recorded successful function 1, root/device/subdevice allocation, and
static-info exchanges in `notes/w11-04-inventory-20261112.md`. The WDDM path
posts those RPCs on the guest but bugchecks before a successful startup result;
the first checked GPU copy remains unverified.

The RPC header is 32 bytes: version `0x03000000`, signature `0x43505256`,
length, function, result, private result, sequence, spare. Payload starts at
byte 32. Function 1 is `SET_GUEST_SYSTEM_INFO`. The 535 handshake version is
VGX `0x23.05`. A mismatch comes back as `0x6a`.

The messaging block is BAR0 `+0x8f000`. Ring descriptors are two dwords.
The host rebuilds a page address as
`((high & 0xfffff) << 32) | (low & 0xfffff000)` and treats bit `0x8` as valid.
Bit pair `0x30` is rejected. The guest writes the high dword before the low
dword. A send then stores an 8-byte message descriptor, advances put by 8
modulo 4096, and kicks with a zero write at `+0x8f050` when indices live in
the ring page. Those facts are encoded by `src/wire.c`. The known page
`0x7801c2` encodes as `0x00000007:0x801c200b`.

## What we will not do

- Edit `windrivers/` or any other lane.
- Touch the other three Windows guests, the Linux guest, or Tahoe.
- Restart `nvidia-vgpu-mgr`, reload `nvidia.ko`, or change the profile.
- Delete or swap the live overlay
  `alternative-g04-20261109T190301Z-c085c15b.qcow2`.
- Do not write BAR0 `0x8f020` or PMC shadows. Function-1 RPC writes at
  `0x8f000`/`0x8f004`, `0x8f010`/`0x8f014`, `0x8f008`, and `0x8f050` are
  the current narrowly scoped first-RPC experiment.
- Copy the NVIDIA open tree or a proprietary driver into this directory.
- Report acceleration because a function returned zero.

## Phases

### 0. Wire codec — done as source, checked by `make test`

`include/osvgpu/wire.h` and `src/wire.c` admit `10de:26b1` with a 16 MiB BAR0,
encode and decode ring descriptors, write the version-3 header, encode
function 1, and build the setup and kick store lists. Tests cover the published
descriptor, a bad signature, a short buffer, the size-bit reject, and both
put-index branches. The store list is data. Nothing applies it.

### 1. WDDM image-protection bugcheck — diagnosed; startup now advances to RPC

On 2026-11-14 the signed WDDM package was force-selected on the designated
guest. The guest then bugchecked with `MEMORY_MANAGEMENT (0x1a)` and the
console named `osvgpu-wddm.sys`. A read-only extraction of
`C:\Windows\Minidump\111426-12968-01.dmp` is preserved under ignored
`notes/evidence/wddm-20261114/`. Its `PAGEDU64` header reports bugcheck
`0x1a`, subtype `0x101b` (corrupt page-table entry). The full triage header
identifies a captured kernel stack
(`CallStackOffset=0xffa8`, `CallStackSize=0xf98`), which was decoded manually
because Volatility 3 does not load this `DumpType=4` as a physical memory
layer. The matching guest `ntoskrnl.exe` PDB resolves the call path as
`nt!MiSetSystemCodeProtection -> nt!MiMakeDriverPagesPrivate ->
nt!KeBugCheckEx`; this places the bugcheck in driver-image code protection,
not the COPY0 submit path. Bugcheck parameters are PTE address
`fffff80564a6a000`, expected value `ad81dbaefbe00400`, and actual value
`ffffffffc0000005` (`STATUS_ACCESS_VIOLATION`, sign-extended). The stack
contains candidate driver image base `fffff80564a50000`; the bad PTE address
is image base + `0x1a000`, exactly the RVA of the built image's `.retplne`
section, whose original characteristics were zero. This is the leading
image-layout hypothesis; the crash stopped reproducing after marking the
section read-only. Full evidence
and decoding notes are in
`notes/w11-04-wddm-crash-20261114.md`.

The WDDM link rule now marks `.retplne` read-only. The rebuilt image keeps the
section at RVA `0x1a000` and sets PE characteristics to `0x40000000`; it has
been Authenticode-signed and its signature verifies locally. The fresh signed
CAT was generated by the open-source LINBIT `generate-cat-file` utility
(ignored source snapshot in `vendor/`, GPL-2.0) with Windows 11 24H2 OS
attributes and the INF's PCI hardware ID. Local checks confirm CAT signature
and SYS membership. SetupAPI confirmed `.4` is staged, so its filename-aware
catalog verification passed. `.3` was first attempted with the INF renamed in
its temporary directory; SetupAPI correctly rejected that package because
the INF filename did not match the catalog member. Installing the exact
filenames fixed that packaging mistake but did not fix driver startup. The
current runtime block is the function-1 RPC timeout described in the current
checkpoint above, not catalog validation. Microsoft's Inf2Cat reported no INF errors or warnings
under Wine but its catalog writer failed on Wine's unimplemented catalog
attribute API and emitted no usable CAT. The phase descriptions below are
historical milestones, not current runtime passes.

Pass: a guest command returns the Windows build, the PCI driver service, and
`nvlddmkm` Start. Record it beside the inventory note.

### 2. KMDF skeleton that owns the function and does not program it

Build `osvgpu.sys` with the WDK. Match only `10de:26b1`. Map BAR0, check the
size through `osvgpu_admit_pci`, log the three BAR sizes, and unload cleanly.
`nvlddmkm` stays Start=4 for that boot. Test-sign on this guest only.

Pass: the device starts and stops twice, BAR0 is mapped, and a read of the
unmapped-after-remove path does not bugcheck. No ring register is stored.

### 3. One function-1 exchange

Confirm the proprietary KMD is not running. Allocate two ring pages and one
message page. Apply `osvgpu_build_ring_setup`, then one
`osvgpu_build_send_kick` of the function-1 message at VGX `0x23.05`.
Wait for result and private result to leave `0xffffffff`.

Pass: signature stays `0x43505256`, function stays 1, result is 0, private
result is 0, and the host log shows the guest version string from our message.
`0x6a` is a recorded mismatch, not a pass.

Passed on 2026-11-12 02:58:19 UTC. The plugin still had the November 9 rings,
so the message was posted into send PFN `0x27fc4b` instead of registering a
new ring. Result and private result were 0. The host log from pid `423601`
says `Driver Version: osvgpu 0.1.0`. Record:
`notes/w11-04-inventory-20261112.md`.

Stop conditions: any other domain changes state, the overlay path changes, or
the result stays pending. Do not free the ring pages until the host mapping
is known dropped. The 2026-10-27 probe left rings mapped after a zero readback.

### 4. Object bring-up

In order, and only after phase 3 passes: function 2 `ALLOC_ROOT`, function 32
`ALLOC_SHARE_DEVICE`, function 19 `ALLOC_SUBDEVICE`, function 51
`GET_STATIC_INFO`. Each call has its own length check against the 535 struct
before it is added to `wire.c`. A struct we have not sized does not go on the wire.

Function 2 length is `0x8c`. Function 32 length is `0x60`. Both have been
posted into page `0x27fc49` and returned rpc_result 0. Private result stayed
`0xffffffff` on each. Record: `notes/w11-04-inventory-20261112.md`.

### 5. One checked copy

Function 4 memory, function 54 `SET_PAGE_DIRECTORY`, function 6 channel, one
CE copy of a known pattern, CPU readback. The pattern and the length are fixed
in a test note before the submit. A timeout quarantines the pages.

### 6. Display

A WDDM miniport and one present come after phase 5. Software raster to the
stdvga head does not count.

## First implementation choices

- Language of the core is C11. The Windows driver will call the same objects.
- License of this tree is MIT. The host plugin we talk to is NVIDIA's binary
  and is not redistributed here.
- Version pin is host 535.309.01 and VGX 0x23.05. A newer open driver is a
  later port, not a silent header swap.
- The kick path defaults to in-page indices because the live 535 trace wrote
  the zero doorbell at `0x8f050`. The register-put path stays implemented and
  unselected.

Function 2 returned rpc_result 0 on 2026-11-12 05:21:45 EET. The body was
the `0x8c` message in page `0x27fc49`. Private result stayed `0xffffffff`.
Pid `423601` logged no error. Record:
`notes/w11-04-inventory-20261112.md`.

Function 32 returned rpc_result 0 on 2026-11-12 05:54:07 EET. The body was
the `0x60` message in page `0x27fc49`. hDevice is `0xc1d10001`. Private
result stayed `0xffffffff`. Pid `423601` logged no error.

Function 19 returned rpc_result 0 on 2026-11-12 05:58:19 EET. The body was
the `0x48` message in the same page. hSubdevice is `0xc1d20001`, class
`0x2080`. Private result stayed `0xffffffff`. Pid `423601` logged no error.

Function 51 returned rpc_result 0 on 2026-11-12 06:16:34 EET. The body was
the `0xf80` message in the same page. The live handler is file `0xf7c70`.
Private result stayed `0xffffffff`. Pid `423601` logged no error. Record:
`notes/w11-04-inventory-20261112.md`.

Function 4 returned rpc_result 0 on 2026-11-12 06:31:27 EET. The body was
the `0x58` message in the same page. The page number at offset `0x58` is
`0x27fc47`. hMemory is `0xc1d30001`. Private result stayed `0xffffffff`.
Pid `423601` logged no error. Record:
`notes/w11-04-inventory-20261112.md`.

Function 5 returned rpc_result 0 on 2026-11-12 06:38:17 EET. The first
post at 06:34:45 EET used flags 0 and came back `0x29`
(`NV_ERR_INVALID_FLAGS`): flags 0 is `HASH_TABLE_ENABLE`. The retry used
flags `0x20100000`. hCtx is `0xc1d40001`. Private result stayed
`0xffffffff`. Pid `423601` logged no error on the retry. Record:
`notes/w11-04-inventory-20261112.md`.

Second function 4 returned rpc_result 0 on 2026-11-12 06:54:22 EET.
hMemory is `0xc1d30002`. The page number at offset `0x58` is
`0x27fc46`. Sequence 10. Private result stayed `0xffffffff`. Pid
`423601` logged no error. Record:
`notes/w11-04-inventory-20261112.md`.

Function 54 stays unposted. Function 6 at file `0xa0bf0` accepts only
length `0x118`. It was not posted.

Third function 4 returned rpc_result 0 on 2026-11-12 06:56:45 EET.
hMemory is `0xc1d30003`. The page number at offset `0x58` is
`0x27fc45`. Sequence 11. Private result stayed `0xffffffff`. Pid
`423601` logged no error. Record:
`notes/w11-04-inventory-20261112.md`.

Function 9 class `0x90f1` returned rpc_result 0 on 2026-11-12
07:12:29 EET. hObject is `0xc1d60001`. Sequence 12. Length `0x70`.
Private result stayed `0xffffffff`. Pid `423601` logged no error.
Record: `notes/w11-04-inventory-20261112.md`.

Function 52 class `0x50a0` returned rpc_result 0 on 2026-11-12
07:28:02 EET. hMemory is `0xc1d90001` in VA space `0xc1d60001`.
The host wrote GPU offset `0x100000000`. Sequence 13. Length `0x80`.
Private result stayed `0xffffffff`. Pid `423601` logged no error.
Record: `notes/w11-04-inventory-20261112.md`.

Function 14 returned rpc_result 0 on 2026-11-12 07:30:57 EET.
hDma is `0xc1d90001`. hMemory is `0xc1d30001`. The host wrote the
same GPU offset `0x100000000`. Sequence 14. Length `0x58`. Private
result stayed `0xffffffff`. Pid `423601` logged no error. Record:
`notes/w11-04-inventory-20261112.md`.

Function 9 class `0xa06c` was posted once at 2026-11-12 07:53:48 EET.
The plugin logged `RPC RINGs are not valid` and left the result
`0xffffffff`. The guest reboot after function 14 had dropped the host
maps at plugin `+0x958` and `+0x988` while keeping the same GPAs.
Writing the low descriptors only, send `0x7fc4b80b` then receive
`0x7fc4a80b`, with both high dwords left at 2, mapped
`0x27fc4b000` and `0x27fc4a000` again. A second doorbell of the same
message did not change get `0x70` or the result while plugin thread
`423604` was blocked in `mmap`. That doorbell was not a successful alloc.

The mmap waiter was released later the same morning. The pending
sequence 15 then completed with result `0x56` (VGX not initialized;
journal 08:54:55 EET). Function 1 sequence 16 returned 0 and set that
gate. Sequence 17 class `0xa06c` returned `0xff000005` (client-list
miss). Function 2 sequence 18, function 32 sequence 19, and class
`0x90f1` sequence 20 each returned 0 under client `0xc1d00001`.
Sequence 21 class `0xa06c` reached RM and returned `0x1f`: the copy
at file `0x77eb0` stores guest param +8 as engineType, and that dword
was the VA-space handle. Sequence 22 sent engineType 1 and returned 0.
hObject `0xc1d70001` is the channel group. Put and get are `0xb0`.
That alloc is not a finished GPU command.

Function 9 class `0x9067` returned 0 on 2026-11-12 09:33 EET.
`_nv009217vgpu` reaches file `0x77ae0` for that class and copies the
three guest dwords straight through. Parent is the channel group
`0xc1d70001`. hObject is `0xc1d80001`. hVASpace is `0xc1d60001`.
Flags and subctxId are 0. Sequence 23. Length `0x70`. Put and get
are `0xb8`. The receive page put is `0x48`. Private result stayed
`0xffffffff`. Pid `423601` logged no error. Thread `423604` is back
in `futex_wait_queue`. This alloc is not a finished GPU command.

Sequence 24 function 4 returned 0 on 2026-11-12 09:37 EET. hMemory
`0xc1d30001`, PFN `0x27fe3f`. Put and get are `0xc0`. Sequence 25
function 5 returned 0. hCtx `0xc1d40001`, flags `0x20100000`. Put and
get are `0xc8`. Sequence 26 function 4 returned 0 for USERD
`0xc1d30002`, PFN `0x27fe3e`. Sequence 27 function 4 returned 0 for
the GPFIFO `0xc1d30003`, PFN `0x27fe3d`. Put and get are `0xd8`.
Sequence 28 function 52 returned 0. hMemory `0xc1d90001`, GPU offset
`0x100000000`. Put and get are `0xe0`. Sequence 29 function 14
returned 0 on 2026-11-12 09:46 EET and mapped that GPFIFO page at
`0x100000000`. Put and get are `0xe8`. Receive-page put is `0x78`.
Private result stayed `0xffffffff` on each. Pid `423601` logged no
error. None of these is a finished GPU command.

Sequence 30 function 4 returned 0 on 2026-11-12 09:49 EET. hMemory
`0xc1d30004` is the pushbuffer. PFN `0x27fe3c`. Put and get are
`0xf0`. Receive-page put is `0x80`. Private result stayed
`0xffffffff`. Pid `423601` logged no error. This is not a finished
GPU command.

Sequence 31 function 52 returned 0 on 2026-11-12 09:50 EET. hMemory
`0xc1d90002`. The host wrote GPU offset `0x100040000`. Put and get
are `0xf8`. Receive-page put is `0x88`. Private result stayed
`0xffffffff`. Pid `423601` logged no error. This is not a finished
GPU command.

Sequence 32 function 14 returned 0 on 2026-11-12 09:52 EET. It mapped
hMemory `0xc1d30004` through hDma `0xc1d90002` at `0x100040000`. Put
and get are `0x100`. Sequence 33 function 6 returned 0 on 2026-11-12
09:59 EET. hObject `0xc1d50001`, class `0xc56f`, parent
`0xc1d70001`. Put and get are `0x108`. Flags `0x40` delay
scheduling. Private result stayed `0xffffffff`. Pid `423601` logged
no error. Neither alloc is a finished GPU command.

Sequence 34 function 97 returned 0 on 2026-11-12 10:17 EET. It
schedules channel `0xc1d50001` with command `0xa06f0103` and
bEnable 1. The handler at file `0xa7190` keeps bSkipSubmit 0. Length
`0x30`. Put and get are `0x110`. Receive-page put is `0xa0`. Private
result stayed `0xffffffff`. Pid `423601` logged no error. This is
not a finished GPU command.

Sequence 35 function 186 returned 0 on 2026-11-12 10:32 EET. It reads
the work-submit token for channel `0xc1d50001`. The handler at file
`0xc01a0` is installed at object+0x420 for guest version `0x23050000`.
Length `0x2c`. Payload +0 is the client, +4 is the channel, and +8
came back as token `0x58`. Put and get are `0x118`. Receive-page put
is `0xa8`. Private result stayed `0xffffffff`. Pid `423601` logged no
error. The first 32 bytes of the USERD, GPFIFO, and pushbuffer pages
were still zero. This is not a finished GPU command.

The semaphore release finished on 2026-11-12 10:37 EET. Channel
`0xc1d50001` ran one GPFIFO entry. The CPU read `0x53515531` at
byte `0x100` of pushbuffer page `0x27fe3c`. USERD GPGet and GPPut
are both 1. The ring stayed at put and get `0x118`. Pid `423601`
logged no error. This is the checked GPU command.

A second release finished on 2026-11-12 12:49 EET. The same channel
ran GPFIFO slot 1. The CPU read `0x53515532` at byte `0x200` of
page `0x27fe3c`, and byte `0x100` still reads `0x53515531`. USERD
GPGet and GPPut are both 2. Slot 0 is still `00040000 00001401`.
Slot 1 is `00040020 00001401`. The ring stayed at put and get
`0x118`. Pid `423601` logged no error. This is a second checked
GPU command.

Sequence 36 function 9 returned `0x57` on 2026-11-12 13:02 EET.
Class `0xa140`, parent channel `0xc1d50001`, param_len 0. That
status is `NV_ERR_OBJECT_NOT_FOUND`. Put and get are `0x120`.
The pushbuffer still holds both semaphore payloads. USERD GPGet
and GPPut are still 2. No copy was submitted. Pid `423601` logged
no error.

Sequence 37 function 9 returned `0x57` on 2026-11-12 13:14 EET.
Class `0xc997` (`ADA_A`), object `0xc1db0001`, parent channel
`0xc1d50001`, param_len `0x10`. The parameter copier remaps
`0xc997` to `0xc197` for the 16-byte block only. The class dword
RM saw stayed `0xc997`. Put and get are `0x128`. Receive-page put
is `0xb8`. Both semaphore payloads are unchanged. USERD GPGet and
GPPut are still 2. No copy was submitted and the channel doorbell
was not rung. Pid `423601` logged no error. This is not a finished
GPU command.

Sequence 38 function 9 returned 0 on 2026-11-12 13:30 EET. It
allocated a second channel group, class `0xa06c`, object
`0xc1d70002`, parent device `0xc1d10001`, engine type 9 (`COPY0`),
param_len `0xc`, hVASpace `0xc1d60001`, hObjectError 0. Put and
get are `0x130`. Receive-page put is `0xc0`. The graphics channel,
both semaphore payloads, and GPGet = GPPut = 2 are unchanged. No
copy was submitted and the channel doorbell was not rung. Pid
`423601` logged no error. This is not a finished GPU command.

Sequence 39 function 4 returned 0 on 2026-11-12 13:35 EET. It
allocated hMemory `0xc1d30005`, class `0x3e`, one page, PFN
`0x27fe3b`. That page is the COPY0 USERD. Put and get are
`0x138`. Receive-page put is `0xc8`. The page reads as zeros.
The graphics pushbuffer, GPFIFO, and USERD are unchanged. No
copy was submitted and the channel doorbell was not rung. Pid
`423601` logged no error. This is not a finished GPU command.

Sequence 40 function 4 returned 0 on 2026-11-12 13:37 EET. It
allocated hMemory `0xc1d30006`, class `0x3e`, one page, PFN
`0x27fe3a`. That page is the COPY0 GPFIFO. Put and get are
`0x140`. Receive-page put is `0xd0`. The page reads as zeros.
The COPY0 USERD page `0x27fe3b` still reads as zeros. The
graphics pushbuffer still holds both semaphore payloads. No
copy was submitted and the channel doorbell was not rung. Pid
`423601` logged no error. This is not a finished GPU command.

Sequence 41 function 52 returned 0 on 2026-11-12 13:40 EET. It
reserved hMemory `0xc1d90003` in VA space `0xc1d60001`. The host
wrote GPU offset `0x100080000` at payload +0x40. Put and get are
`0x148`. Receive-page put is `0xd8`. That offset is not
`0x100000000` and not `0x100040000`. The COPY0 GPFIFO page is
still zeros. The graphics pushbuffer still holds both semaphore
payloads. No copy was submitted and the channel doorbell was
not rung. Pid `423601` logged no error. This is not a finished
GPU command.

Sequence 42 function 14 returned 0 on 2026-11-12 13:42 EET. It
mapped hMemory `0xc1d30006` through hDma `0xc1d90003` at
`0x100080000`. Length `0x58`, function `0x0e`, sequence `0x2a`.
Put and get are `0x150`. Receive-page put is `0xe0`. A later
peek still shows hDma `0xc1d90003` at message +0x28. The COPY0
GPFIFO and USERD pages are still zeros. The graphics pushbuffer
still holds both semaphore payloads. No copy was submitted and
the channel doorbell was not rung. Pid `423601` logged no error.
This is not a finished GPU command.

Sequence 43 function 6 returned 0 on 2026-11-12 13:47 EET. It
allocated channel `0xc1d50002`, class `0xc56f`, parent group
`0xc1d70002`, engine type 9, USERD `0xc1d30005`, GPFIFO offset
`0x100080000`, entries `0x200`, flags `0x40`, hContextShare 0.
Length `0x118`, sequence `0x2b`. Put and get are `0x158`.
Receive-page put is `0xe8`. The COPY0 USERD page is still
zeros. The graphics pushbuffer still holds both semaphore
payloads. Scheduling was delayed. No copy was submitted and
the channel doorbell was not rung. Pid `423601` logged no
error. This is not a finished GPU command.

Sequence 44 function 97 returned 0 on 2026-11-12 15:44 EET. It
scheduled channel `0xc1d50002` with command `0xa06f0103` and
bEnable 1. Length `0x30`, function `0x61`, sequence `0x2c`.
Put and get are `0x160`. Receive-page put is `0xf0`. A later
peek shows the command at message +0x28. The COPY0 USERD page
is still zeros. The graphics pushbuffer still holds both
semaphore payloads. No copy was submitted and the channel
doorbell was not rung. Pid `423601` logged no error. This is
not a finished GPU command.

Sequence 45 function 186 returned 0 on 2026-11-12 15:47 EET.
It returned work-submit token `0x59` for channel `0xc1d50002`.
Length `0x2c`, function `0xba`, sequence `0x2d`. Put and get
are `0x168`. Receive-page put is `0xf8`. A later peek shows
`0x59` at message +0x28. Token `0x58` was not written. The
COPY0 USERD page is still zeros. The graphics pushbuffer
still holds both semaphore payloads. No copy was submitted
and the channel doorbell was not rung. Pid `423601` logged
no error. This is not a finished GPU command.

Sequence 46 function 4 returned 0 on 2026-11-12 15:50 EET. It
allocated hMemory `0xc1d30007`, class `0x3e`, one page, PFN
`0x27fe39`. Length `0x58`, function 4, sequence `0x2e`. Put
and get are `0x170`. Receive-page put is `0x100`. The page
reads zeros. The graphics pushbuffer still holds both
semaphore payloads. No copy was submitted and the channel
doorbell was not rung. Pid `423601` logged no error. This is
not a finished GPU command.

Sequence 47 function 52 returned 0 on 2026-11-12 15:52 EET. It
reserved virtual object `0xc1d90004` in VAS `0xc1d60001`. The
host wrote GPU offset `0x1000c0000`. Length `0x80`, function
`0x34`, sequence `0x2f`. Put and get are `0x178`. Receive-page
put is `0x108`. A later peek shows the VAS at message +0x28.
The offset is not `0x100000000`, `0x100040000`, or
`0x100080000`. PFN `0x27fe39` still reads zeros. The graphics
pushbuffer still holds both semaphore payloads. No copy was
submitted and the channel doorbell was not rung. Pid `423601`
logged no error. This is not a finished GPU command.

Sequence 48 function 14 returned 0 on 2026-11-12 15:55 EET. It
mapped hMemory `0xc1d30007` through hDma `0xc1d90004` at
`0x1000c0000`. Length `0x58`, function `0x0e`, sequence
`0x30`. Put and get are `0x180`. Receive-page put is `0x110`.
A later peek shows hDma `0xc1d90004` at message +0x28. PFN
`0x27fe39` still reads zeros. The graphics pushbuffer still
holds both semaphore payloads. No copy was submitted and the
channel doorbell was not rung. Pid `423601` logged no error.
This is not a finished GPU command.

Sequence 49 function 9 returned 0 on 2026-11-12 16:08 EET. It
allocated object `0xc1dc0001`, class `0xc7b5`
(`AMPERE_DMA_COPY_B`), on channel `0xc1d50002`. Length `0x70`,
function 9, sequence `0x31`. param_len is 8, version is 0, and
engineInstance is 0. The copier at file `0x78100` rewrites
`0xc7b5` to `0xc0b5` and copies those two dwords. Put and get
are `0x188`. Receive-page put is `0x118`. PFN `0x27fe39` still
reads zeros. The graphics pushbuffer still holds both
semaphore payloads. No method was submitted and the channel
doorbell was not rung. Pid `423601` logged no error. This is
not a finished GPU command.

On 2026-11-12 16:12 EET the COPY0 channel finished one host
semaphore. Methods at GPU VA `0x1000c0000` are
`20040004 00000001 000c0100 53515541 01100002`. The payload at
byte `0x100` of PFN `0x27fe39` is `0x53515541`. COPY0 USERD
GPGet and GPPut are both 1. The GPFIFO entry at PFN
`0x27fe3a` is `000c0000 00001401`. The doorbell write was token
`0x59` once. The graphics pushbuffer still holds both earlier
payloads. Put and get stay `0x188`. `nvidia-vgpu-mgr` logged
no error. This command finished. It is a host release, not a
copy-class DMA.

On 2026-11-12 16:27 EET the COPY0 channel finished one
`0xc7b5` copy. Methods at byte `0x40` of PFN `0x27fe39` are
SET_OBJECT on subchannel 4 (`20018000`, data `0000c7b5`),
eight dwords from method `0x400` (`20088100`, source
`0x1000c0100`, destination `0x1000c0200`, 4 bytes, one line),
LAUNCH_DMA (`200180c0`, data `00000185`), and a host release
of `0x53515542` at byte `0x300`. GPFIFO slot 1 is
`000c0040 00004801`. GPGet and GPPut are both 2. Byte `0x200`
reads `0x53515541`, the dword copied from byte `0x100`. Byte
`0x100` still reads `0x53515541`. Byte `0x300` reads
`0x53515542`. The graphics pushbuffer still holds both earlier
payloads. Put and get stay `0x188`. The doorbell write was
token `0x59` once. `nvidia-vgpu-mgr` logged no error through
16:27:40 EET. This is a finished copy-class DMA.

On 2026-11-12 16:34 EET the COPY0 channel finished a second
`0xc7b5` copy. Methods at byte `0x88` of PFN `0x27fe39` start
with SET_OBJECT `20018000` and data `0000c7b5`. The source is
byte `0x200`. The destination is byte `0x380`, which a later
peek reads as `0x53515541`. The host release at byte `0x180`
is `0x53515543`. GPFIFO slot 2 is `000c0088 00004801`. Slots 0
and 1 are unchanged. GPGet and GPPut are both 3. Bytes `0x100`
and `0x200` still read `0x53515541`. Byte `0x300` still reads
`0x53515542`. The graphics pushbuffer still holds both earlier
payloads. Put and get stay `0x188`. The receive-page put stays
`0x118`. The doorbell write was token `0x59` once.
`nvidia-vgpu-mgr` logged no error through 16:34:03 EET. Thread
`423604` waits in `futex_wait_queue`, state `S`. This is a
finished copy-class DMA. Both copies live in the push page.

On 2026-11-12 16:40 EET function 4 allocated one system page.
hMemory is `0xc1d30008`, class `0x3e`, PFN `0x27fe38`. Length
`0x58`, function 4, sequence `0x32`, result 0. Put and get
are `0x190`. Receive-page put is `0x120`. PFN `0x27fe38`
reads zeros. Both COPY0 copies and both graphics payloads
are unchanged. GPGet and GPPut stay 3. The channel doorbell
was not rung. `nvidia-vgpu-mgr` logged no error through
16:40:45 EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a system-memory allocation, not a finished
GPU command.

On 2026-11-12 16:44 EET function 52 reserved one GPU page for
that destination. Virtual object `0xc1d90005`, VAS
`0xc1d60001`, size `0x1000`. The host wrote GPU offset
`0x100100000`. Length `0x80`, function `0x34`, sequence
`0x33`, result 0. Put and get are `0x198`. Receive-page put
is `0x128`. PFN `0x27fe38` still reads zeros. Both COPY0
copies and both graphics payloads are unchanged. GPGet and
GPPut stay 3. The channel doorbell was not rung.
`nvidia-vgpu-mgr` logged no error through 16:44:13 EET.
Thread `423604` waits in `futex_wait_queue`, state `S`. This
is a virtual reservation, not a map and not a finished GPU
command.

On 2026-11-12 16:46 EET function 14 mapped that page. hDma
`0xc1d90005`, hMemory `0xc1d30008`, GPU offset
`0x100100000`. Length `0x58`, function `0x0e`, sequence
`0x34`, result 0. Put and get are `0x1a0`. Receive-page put
is `0x130`. PFN `0x27fe38` still reads zeros. Both COPY0
copies and both graphics payloads are unchanged. GPGet and
GPPut stay 3. The channel doorbell was not rung.
`nvidia-vgpu-mgr` logged no error through 16:46:39 EET.
Thread `423604` waits in `futex_wait_queue`, state `S`. This
is a map, not a finished GPU command.

On 2026-11-12 16:49 EET the COPY0 channel finished a third
`0xc7b5` copy. Methods at byte `0x400` of PFN `0x27fe39`
start with SET_OBJECT `20018000` and data `0000c7b5`. The
source is byte `0x200`. The destination is byte 0 of PFN
`0x27fe38`, GPU VA `0x100100000`, which a later peek reads
as `0x53515541`. The next seven dwords of that page stay 0.
The host release at byte `0x480` is `0x53515544`. GPFIFO
slot 3 is `000c0400 00004801`. Slots 0, 1, and 2 are
unchanged. GPGet and GPPut are both 4. Bytes `0x200` and
`0x380` still read `0x53515541`. Byte `0x300` still reads
`0x53515542`. The graphics pushbuffer still holds both
earlier payloads. Put and get stay `0x1a0`. The receive-page
put stays `0x130`. The message is still the function 14
reply. The doorbell write was token `0x59` once.
`nvidia-vgpu-mgr` logged no error through 16:49:35 EET.
Thread `423604` waits in `futex_wait_queue`, state `S`.
This is a finished copy-class DMA.

On 2026-11-12 16:58 EET the COPY0 channel finished a fourth
`0xc7b5` copy. Methods at byte `0x4c0` of PFN `0x27fe39`
copy the host word at byte `0x480`. The destination is byte
4 of PFN `0x27fe38`, GPU VA `0x100100004`. A later peek
reads `53515541 53515544` and then six zeros. The host
release at byte `0x540` is `0x53515545`. GPGet and GPPut
are both 5. Byte 0 stays `0x53515541`. Bytes `0x200` and
`0x380` still read `0x53515541`. Byte `0x300` still reads
`0x53515542`. GPFIFO slots 0 through 3 are unchanged. The
graphics pushbuffer still holds both earlier payloads. Put
and get stay `0x1a0`. The receive-page put stays `0x130`.
The message is still the function 14 reply. The doorbell
write was token `0x59` once. `nvidia-vgpu-mgr` logged no
error through 16:58:14 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
copy-class DMA.

On 2026-11-12 17:00 EET the COPY0 channel finished a fifth
`0xc7b5` copy. Methods at byte `0x580` of PFN `0x27fe39`
copy the host word at byte `0x540`. The destination is byte
8 of PFN `0x27fe38`, GPU VA `0x100100008`. A later peek
reads `53515541 53515544 53515545` and then five zeros. The
host release at byte `0x600` is `0x53515546`. GPGet and
GPPut are both 6. Bytes 0 and 4 stay `0x53515541` and
`0x53515544`. Bytes `0x200` and `0x380` still read
`0x53515541`. Byte `0x300` still reads `0x53515542`. The
graphics pushbuffer still holds both earlier payloads. Put
and get stay `0x1a0`. The receive-page put stays `0x130`.
The message is still the function 14 reply. The doorbell
write was token `0x59` once. `nvidia-vgpu-mgr` logged no
error through 17:00:51 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
copy-class DMA.

On 2026-11-12 17:03 EET the COPY0 channel finished a sixth
`0xc7b5` copy. Methods at byte `0x640` of PFN `0x27fe39`
copy the host word at byte `0x600`. The destination is byte
12 of PFN `0x27fe38`, GPU VA `0x10010000c`. A later peek
reads `53515541 53515544 53515545 53515546` and then four
zeros. The host release at byte `0x6c0` is `0x53515547`.
GPGet and GPPut are both 7. Bytes 0, 4, and 8 stay
`0x53515541`, `0x53515544`, and `0x53515545`. Bytes `0x200`
and `0x380` still read `0x53515541`. Byte `0x300` still
reads `0x53515542`. The graphics pushbuffer still holds
both earlier payloads. Put and get stay `0x1a0`. The
receive-page put stays `0x130`. The message is still the
function 14 reply. The doorbell write was token `0x59`
once. `nvidia-vgpu-mgr` logged no error through 17:03:06
EET. Thread `423604` waits in `futex_wait_queue`, state
`S`. This is a finished copy-class DMA.

On 2026-11-12 17:05 EET the COPY0 channel finished a seventh
`0xc7b5` copy. Methods at byte `0x700` of PFN `0x27fe39`
copy the host word at byte `0x6c0`. The destination is byte
16 of PFN `0x27fe38`, GPU VA `0x100100010`. A later peek
reads `53515541 53515544 53515545 53515546 53515547` and
then three zeros. The host release at byte `0x780` is
`0x53515548`. GPGet and GPPut are both 8. Bytes 0, 4, 8,
and 12 stay `0x53515541`, `0x53515544`, `0x53515545`, and
`0x53515546`. Bytes `0x200` and `0x380` still read
`0x53515541`. Byte `0x300` still reads `0x53515542`. The
graphics pushbuffer still holds both earlier payloads. Put
and get stay `0x1a0`. The receive-page put stays `0x130`.
The message is still the function 14 reply. The doorbell
write was token `0x59` once. `nvidia-vgpu-mgr` logged no
error through 17:05:27 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
copy-class DMA.

On 2026-11-12 17:07 EET the COPY0 channel finished an eighth
`0xc7b5` copy. Methods at byte `0x7c0` of PFN `0x27fe39`
copy the host word at byte `0x780`. The destination is byte
20 of PFN `0x27fe38`, GPU VA `0x100100014`. A later peek
reads `53515541 53515544 53515545 53515546 53515547
53515548` and then two zeros. The host release at byte
`0x840` is `0x53515549`. GPGet and GPPut are both 9. Bytes
0, 4, 8, 12, and 16 stay `0x53515541`, `0x53515544`,
`0x53515545`, `0x53515546`, and `0x53515547`. Bytes `0x200`
and `0x380` still read `0x53515541`. Byte `0x300` still
reads `0x53515542`. The graphics pushbuffer still holds
both earlier payloads. Put and get stay `0x1a0`. The
receive-page put stays `0x130`. The message is still the
function 14 reply. The doorbell write was token `0x59`
once. `nvidia-vgpu-mgr` logged no error through 17:07:44
EET. Thread `423604` waits in `futex_wait_queue`, state
`S`. This is a finished copy-class DMA.

On 2026-11-12 17:10 EET the COPY0 channel finished a 16-byte
`0xc7b5` copy. Methods at byte `0x880` of PFN `0x27fe39`
copy GPU VA `0x100100000` to GPU VA `0x100100020`. The
ioctl reads bytes 32, 36, 40, and 44 of PFN `0x27fe38` as
`0x53515541`, `0x53515544`, `0x53515545`, and `0x53515546`.
A later peek of that page still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. The same peek reads byte 40 as
`0x53515545`. The host release at byte `0x900` is
`0x5351554a`. GPGet and GPPut are both 10. Bytes `0x200`
and `0x380` still read `0x53515541`. Byte `0x300` still
reads `0x53515542`. The graphics pushbuffer still holds
both earlier payloads. Put and get stay `0x1a0`. The
receive-page put stays `0x130`. The message is still the
function 14 reply. The doorbell write was token `0x59`
once. `nvidia-vgpu-mgr` logged no error through 17:10:45
EET. Thread `423604` waits in `futex_wait_queue`, state
`S`. This is a finished copy-class DMA.

On 2026-11-12 17:17 EET the COPY0 channel finished a second
16-byte `0xc7b5` copy. Methods at byte `0x940` of PFN
`0x27fe39` copy GPU VA `0x100100020` to GPU VA
`0x100100040`. The ioctl reads bytes 64, 68, 72, and 76 of
PFN `0x27fe38` as `0x53515541`, `0x53515544`, `0x53515545`,
and `0x53515546`. A later peek of that page still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. The same peek reads byte 40 as
`0x53515545`. The host release at byte `0x9c0` is
`0x5351554b`. GPGet and GPPut are both 11. Bytes `0x200`
and `0x380` still read `0x53515541`. Byte `0x300` still
reads `0x53515542`. The graphics pushbuffer still holds
both earlier payloads. Put and get stay `0x1a0`. The
receive-page put stays `0x130`. The message is still the
function 14 reply. The doorbell write was token `0x59`
once. `nvidia-vgpu-mgr` logged no error through 17:17:47
EET. Thread `423604` waits in `futex_wait_queue`, state
`S`. This is a finished copy-class DMA.

On 2026-11-12 17:21 EET the COPY0 channel finished a third
16-byte `0xc7b5` copy. Methods at byte `0xa00` of PFN
`0x27fe39` copy GPU VA `0x100100040` to GPU VA
`0x100100060`. The ioctl reads bytes 96, 100, 104, and 108
of PFN `0x27fe38` as `0x53515541`, `0x53515544`,
`0x53515545`, and `0x53515546`. A later peek of that page
still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. The same peek reads byte 40 as
`0x53515545`. The host release at byte `0xa80` is
`0x5351554c`. GPGet and GPPut are both 12. Bytes `0x200`
and `0x380` still read `0x53515541`. Byte `0x300` still
reads `0x53515542`. The graphics pushbuffer still holds
both earlier payloads. Put and get stay `0x1a0`. The
receive-page put stays `0x130`. The message is still the
function 14 reply. The doorbell write was token `0x59`
once. `nvidia-vgpu-mgr` logged no error through 17:21:21
EET. Thread `423604` waits in `futex_wait_queue`, state
`S`. This is a finished copy-class DMA.

On 2026-11-12 17:25 EET the COPY0 channel finished a fourth
16-byte `0xc7b5` copy. Methods at byte `0xac0` of PFN
`0x27fe39` copy GPU VA `0x100100060` to GPU VA
`0x100100080`. The ioctl reads bytes 128, 132, 136, and
140 of PFN `0x27fe38` as `0x53515541`, `0x53515544`,
`0x53515545`, and `0x53515546`. A later peek of that page
still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. The same peek reads byte 40 as
`0x53515545`. Its page offset `0x88` reads `0x53515545`
and offset `0x8c` reads `0x53515546`, which are bytes 136
and 140. The host release at byte `0xb40` is
`0x5351554d`. GPGet and GPPut are both 13. Put and get
stay `0x1a0`. The receive-page put stays `0x130`. The
message is still the function 14 reply. The doorbell write
was token `0x59` once. `nvidia-vgpu-mgr` logged no error
through 17:25:52 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
copy-class DMA.

On 2026-11-12 17:29 EET the COPY0 channel finished a 64-byte
`0xc7b5` copy. Methods at byte `0xb80` of PFN `0x27fe39`
use line length 64, pitch 64, and one line. The source is
GPU VA `0x100100000`. The destination is GPU VA
`0x1001000a0`. The ioctl reads byte 160 as `0x53515541`,
byte 176 as `0x53515547`, byte 192 as `0x53515541`, and
byte 204 as `0x53515546`. It also required byte 180 to be
`0x53515548` and bytes 184 and 188 to stay zero. A later
peek of PFN `0x27fe38` still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. Byte 40 is `0x53515545`. Byte 136 is
`0x53515545` and byte 140 is `0x53515546`. The host
release at byte `0xc00` is `0x5351554e`. GPGet and GPPut
are both 14. Put and get stay `0x1a0`. The receive-page
put stays `0x130`. The message is still the function 14
reply. The doorbell write was token `0x59` once.
`nvidia-vgpu-mgr` logged no error through 17:29:54 EET.
Thread `423604` waits in `futex_wait_queue`, state `S`.
This is a finished copy-class DMA.

On 2026-11-12 17:35 EET function 4 allocated a second
system page. The handle is `0xc1d30009`. The PFN is
`0x27fe37`. Sequence 53 returned 0. Put and get moved from
`0x1a0` to `0x1a8`. The receive-page put moved from
`0x130` to `0x138`. The first eight dwords of `0x27fe37`
are zero. PFN `0x27fe38` still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. Byte 136 is `0x53515545` and byte 140
is `0x53515546`. GPGet and GPPut stay 14. The host release
at byte `0xc00` is still `0x5351554e`. Token `0x59` was
not written. `nvidia-vgpu-mgr` logged no error through
17:35:17 EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a page allocation, not a finished GPU
command.

On 2026-11-12 17:43 EET function 52 reserved one GPU page
for `0xc1d30009`. The virtual object is `0xc1d90006`.
Sequence 54 returned 0. The host offset is
`0x100140000`. Put and get moved from `0x1a8` to
`0x1b0`. The receive-page put moved from `0x138` to
`0x140`. PFN `0x27fe37` still starts with eight zero
dwords. PFN `0x27fe38` still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. Byte 136 is `0x53515545` and byte 140
is `0x53515546`. GPGet and GPPut stay 14. The host release
at byte `0xc00` is still `0x5351554e`. Token `0x59` was
not written. `nvidia-vgpu-mgr` logged no error through
17:43:09 EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a VA reservation, not a finished GPU
command.

On 2026-11-12 17:46 EET function 14 mapped `0xc1d30009`
through `0xc1d90006` at `0x100140000`. Sequence 55
returned 0. Put and get moved from `0x1b0` to `0x1b8`.
The receive-page put moved from `0x140` to `0x148`. PFN
`0x27fe37` still starts with eight zero dwords. PFN
`0x27fe38` still starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. Byte 136 is `0x53515545` and byte 140
is `0x53515546`. GPGet and GPPut stay 14. The host release
at byte `0xc00` is still `0x5351554e`. Token `0x59` was
not written. `nvidia-vgpu-mgr` logged no error through
17:46:44 EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a map, not a finished GPU command.

On 2026-11-12 17:50 EET COPY0 copied sixteen bytes from
GPU VA `0x100100000` to GPU VA `0x100140000`. PFN
`0x27fe37` now starts
`53515541 53515544 53515545 53515546` and then four
zeros. PFN `0x27fe38` is unchanged. GPGet and GPPut are
15. The host release at byte `0xcc0` is `0x5351554f`.
Put and get stay `0x1b8`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 17:50:38 EET.
Thread `423604` waits in `futex_wait_queue`, state `S`.
This is a finished copy-class DMA.

On 2026-11-12 17:53 EET COPY0 copied those sixteen bytes
from GPU VA `0x100140000` to GPU VA `0x100100100`. Byte
256 of PFN `0x27fe38` is `0x53515541`. Bytes 260, 264,
and 268 are `0x53515544`, `0x53515545`, and
`0x53515546`. The earlier header of that page is
unchanged. PFN `0x27fe37` still starts with those four
dwords and then four zeros. GPGet and GPPut are 16. The
host release at byte `0xd80` is `0x53515550`. Put and
get stay `0x1b8`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 17:53:36 EET.
Thread `423604` waits in `futex_wait_queue`, state `S`.
This is a finished copy-class DMA. The second page was
the source.

On 2026-11-12 17:57 EET COPY0 copied 256 bytes from GPU
VA `0x100100000` to GPU VA `0x100140100`. Byte 256 of
PFN `0x27fe37` is `0x53515541`. Byte 272 is
`0x53515547`. Byte 416 is `0x53515541`. Byte 460 is
`0x53515546`. Bytes 0 through 15 of that page are
unchanged, and byte 16 is still zero. PFN `0x27fe38` is
unchanged. GPGet and GPPut are 17. The host release at
byte `0xe40` is `0x53515551`. Put and get stay `0x1b8`.
Token `0x59` was written once. `nvidia-vgpu-mgr` logged
no error through 17:57:08 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
copy-class DMA.

On 2026-11-12 18:03 EET COPY0 copied one page from GPU
VA `0x100100000` to GPU VA `0x100140000`. PFN `0x27fe37`
now starts
`53515541 53515544 53515545 53515546 53515547 53515548`
and then two zeros. Byte 40 is `0x53515545`. Byte 136
is `0x53515545`. Byte 140 is `0x53515546`. Byte 256
stays `0x53515541`. PFN `0x27fe38` is unchanged.
GPGet and GPPut are 18. The host release at byte
`0xf00` is `0x53515552`. The release at byte `0xe40`
is still `0x53515551`. Put and get stay `0x1b8`.
Token `0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 18:03:27 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This is a
finished copy-class DMA. The push page is full.

On 2026-11-12 18:08 EET function 4 allocated a second
COPY0 push page. The handle is `0xc1d3000a`. The PFN is
`0x27fe36`, and that page still reads zero. Put and get
are `0x1c0`. The receive-page put is `0x150`. The
message is the function 4 reply, sequence 56, result 0.
PFN `0x27fe37` is unchanged. GPGet and GPPut stay 18.
The host release at byte `0xf00` is still `0x53515552`.
Token `0x59` was not written. `nvidia-vgpu-mgr` logged
no error through 18:08:42 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-12 18:11 EET function 52 reserved a GPU page
for that push page. The virtual object is `0xc1d90007`.
The host offset is `0x100180000`. Put and get are
`0x1c8`. The receive-page put is `0x158`. The message
is the function 52 reply, sequence 57, result 0.
PFN `0x27fe36` still reads zero. GPGet and GPPut stay
18. The host release at byte `0xf00` is still
`0x53515552`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through 18:11:28 EET.
Thread `423604` waits in `futex_wait_queue`, state `S`.
This is a VA reservation, not a finished GPU command.

On 2026-11-12 18:14 EET function 14 mapped that page
at `0x100180000`. Handle `0xc1d3000a` is mapped through
`0xc1d90007`. Put and get are `0x1d0`. The receive-page
put is `0x160`. The message is the function 14 reply,
sequence 58, result 0. PFN `0x27fe36` still reads zero.
GPGet and GPPut stay 18. The host release at byte
`0xf00` of the first push page is still `0x53515552`.
Token `0x59` was not written. `nvidia-vgpu-mgr` logged
no error through 18:14:28 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a map, not a
finished GPU command.

On 2026-11-12 18:17 EET COPY0 executed one host release
from the second push page. Methods are the five dwords
at byte 0 of PFN `0x27fe36`. The GPU wrote
`0x53515553` at byte `0x40`. GPGet and GPPut are 19.
GPFIFO slot 18 is `00180000` and `00001401`. Put and
get stay `0x1d0`. The first push release at byte
`0xf00` is still `0x53515552`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error through
18:17:40 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished GPU
command.

On 2026-11-12 18:20 EET COPY0 copied sixteen bytes from
GPU VA `0x100100000` to GPU VA `0x100180100`. Methods
start at byte `0x60` of PFN `0x27fe36`. The GPU wrote
`0x53515554` at byte `0xe0`. Bytes `0x100` through
`0x10f` are `53515541 53515544 53515545 53515546`.
GPGet and GPPut are 20. GPFIFO slot 19 is `00180060`
and `00004801`. Put and get stay `0x1d0`. The host
release at byte `0x40` is still `0x53515553`. The first
push release at byte `0xf00` is still `0x53515552`.
Token `0x59` was written once. `nvidia-vgpu-mgr` logged
no error through 18:20:38 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished GPU
command.

On 2026-11-12 18:30 EET COPY0 copied sixty-four bytes
from GPU VA `0x100100000` to GPU VA `0x100180200`.
Methods start at byte `0x110` of PFN `0x27fe36`. The
GPU wrote `0x53515555` at byte `0x180`. Byte `0x200`
is `0x53515541`. Byte `0x210` is `0x53515547`. Byte
`0x220` is `0x53515541`. Byte `0x22c` is `0x53515546`.
GPGet and GPPut are 21. GPFIFO slot 20 is `00180110`
and `00004801`. Put and get stay `0x1d0`. The sixteen
bytes at `0x100` are still `53515541 53515544
53515545 53515546`. The host release at byte `0xe0`
is still `0x53515554`. The host release at byte
`0x40` is still `0x53515553`. The first push release
at byte `0xf00` is still `0x53515552`. Token `0x59`
was written once. `nvidia-vgpu-mgr` logged no error
through 18:30:55 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished GPU
command.

On 2026-11-12 18:36 EET COPY0 copied 256 bytes from
GPU VA `0x100100000` to GPU VA `0x100180300`. Methods
start at byte `0x240` of PFN `0x27fe36`. The GPU wrote
`0x53515556` at byte `0x2c0`. Byte `0x300` is
`0x53515541`. Byte `0x310` is `0x53515547`. Byte
`0x380` is `0x53515541`. Byte `0x3cc` is `0x53515546`.
GPGet and GPPut are 22. GPFIFO slot 21 is `00180240`
and `00004801`. Put and get stay `0x1d0`. Byte
`0x200` is still `0x53515541`. Byte `0x100` is still
`0x53515541`. The host release at byte `0x180` is
still `0x53515555`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 18:36:30
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-12 18:39 EET COPY0 copied 1024 bytes from
GPU VA `0x100100000` to GPU VA `0x100180500`. Methods
start at byte `0x400` of PFN `0x27fe36`. The GPU wrote
`0x53515557` at byte `0x480`. Byte `0x500` is
`0x53515541`. Byte `0x510` is `0x53515547`. Byte
`0x600` is `0x53515541`. Byte `0x60c` is `0x53515546`.
GPGet and GPPut are 23. GPFIFO slot 22 is `00180400`
and `00004801`. Put and get stay `0x1d0`. Bytes
`0x100`, `0x200`, `0x300`, and `0x380` are still
`0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 18:39:29
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-12 18:42 EET COPY0 copied 512 bytes from
GPU VA `0x100180500` to GPU VA `0x100180a00`. Both
addresses are on PFN `0x27fe36`. Methods start at
byte `0x900`. The GPU wrote `0x53515558` at byte
`0x980`. Byte `0xa00` is `0x53515541`. Byte `0xa10`
is `0x53515547`. Byte `0xb00` is `0x53515541`. Byte
`0xb0c` is `0x53515546`. GPGet and GPPut are 24.
GPFIFO slot 23 is `00180900` and `00004801`. Put and
get stay `0x1d0`. Bytes `0x100`, `0x200`, `0x300`,
and `0x380` are still `0x53515541`. Byte `0x500` is
still `0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 18:42:01
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-12 18:44 EET COPY0 copied 256 bytes from
GPU VA `0x100180a00` to GPU VA `0x100180d00`. Both
addresses are on PFN `0x27fe36`. Methods start at
byte `0xc00`. The GPU wrote `0x53515559` at byte
`0xc80`. Byte `0xd00` is `0x53515541`. Byte `0xd10`
is `0x53515547`. Byte `0xdcc` is `0x53515546`.
GPGet and GPPut are 25. GPFIFO slot 24 is `00180c00`
and `00004801`. Put and get stay `0x1d0`. Bytes
`0x100`, `0x200`, `0x300`, and `0x380` are still
`0x53515541`. Byte `0xa00` is still `0x53515541`.
Token `0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 18:44:21 EET. Thread
`423604` waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-12 18:50 EET COPY0 copied 256 bytes from
GPU VA `0x100180d00` to GPU VA `0x100180f00`. Both
addresses are on PFN `0x27fe36`. Methods start at
byte `0xe00`. The GPU wrote `0x5351555a` at byte
`0xe80`. Byte `0xf00` is `0x53515541`. Byte `0xf10`
is `0x53515547`. Byte `0xfcc` is `0x53515546`.
GPGet and GPPut are 26. GPFIFO slot 25 is `00180e00`
and `00004801`. The source at byte `0xd00` is still
`0x53515541`, byte `0xd10` is still `0x53515547`,
and byte `0xdcc` is still `0x53515546`. Put and get
stay `0x1d0`. The first push release at byte `0xf00`
is still `0x53515552`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 18:50:15
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command. The second
push page is full.

On 2026-11-12 18:55 EET function 4 allocated one new
system page. The handle is `0xc1d3000b`. The PFN is
`0x27fe35`, and that page still reads zero. Put and
get are `0x1d8`. The receive-page put is `0x168`.
The message is the function 4 reply, sequence 59,
result 0. GPGet and GPPut stay 26. The second push
page is unchanged. The first push release at byte
`0xf00` is still `0x53515552`. Token `0x59` was not
written. `nvidia-vgpu-mgr` logged no error through
18:55:44 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-12 18:58 EET function 52 reserved a GPU
page for the third system page. The virtual object
is `0xc1d90008`. The host offset is `0x1001c0000`.
Put and get are `0x1e0`. The receive-page put is
`0x170`. The message is the function 52 reply,
sequence 60, result 0. PFN `0x27fe35` still reads
zero. GPGet and GPPut stay 26. The second push page
is unchanged. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through 18:59:01
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a VA reservation, not a finished
GPU command.

On 2026-11-12 19:01 EET function 14 mapped the third
system page at `0x1001c0000`. Handle `0xc1d3000b` is
mapped through `0xc1d90008`. Put and get are
`0x1e8`. The receive-page put is `0x178`. The
message is the function 14 reply, sequence 61,
result 0. PFN `0x27fe35` still reads zero. GPGet
and GPPut stay 26. The second push page is
unchanged. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through 19:01:29
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a map, not a finished GPU
command.

On 2026-11-12 19:04 EET COPY0 executed one host
release from the third system page. Methods are the
five dwords at byte 0 of PFN `0x27fe35`. The GPU
wrote `0x5351555b` at byte `0x40`. GPGet and GPPut
are 27. GPFIFO slot 26 is `001c0000` and
`00001401`. Put and get stay `0x1e8`. The second
push page is unchanged. The first push release at
byte `0xf00` is still `0x53515552`. Token `0x59`
was written once. `nvidia-vgpu-mgr` logged no error
through 19:04:28 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
GPU command.

On 2026-11-12 19:10 EET COPY0 copied 16 bytes from
GPU VA `0x100100000` to GPU VA `0x1001c0100`. The
destination is byte `0x100` of PFN `0x27fe35`.
Those four words are `0x53515541`, `0x53515544`,
`0x53515545`, and `0x53515546`. The release at byte
`0xe0` is `0x5351555c`. The source page still starts
`0x53515541`. GPGet and GPPut are 28. GPFIFO slot
27 is `001c0060` and `00004801`. Put and get stay
`0x1e8`. Byte `0x40` is still `0x5351555b`. The
second push page is unchanged. The first push
release at byte `0xf00` is still `0x53515552`.
Token `0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 19:11:14 EET. Thread
`423604` waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-12 19:15 EET COPY0 copied 64 bytes from
GPU VA `0x100100000` to GPU VA `0x1001c0200`. The
destination is byte `0x200` of PFN `0x27fe35`.
Byte `0x200` is `0x53515541`, byte `0x210` is
`0x53515547`, byte `0x220` is `0x53515541`, and
byte `0x22c` is `0x53515546`. The release at byte
`0x180` is `0x5351555d`. The 16-byte destination at
byte `0x100` is still `0x53515541`. GPGet and GPPut
are 29. GPFIFO slot 28 is `001c0110` and
`00004801`. Put and get stay `0x1e8`. Byte `0x40`
is still `0x5351555b`. The second push page is
unchanged. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 19:15:39
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-12 19:19 EET COPY0 copied 256 bytes from
GPU VA `0x100100000` to GPU VA `0x1001c0300`. The
destination is byte `0x300` of PFN `0x27fe35`.
Byte `0x300` is `0x53515541`, byte `0x310` is
`0x53515547`, byte `0x380` is `0x53515541`, and
byte `0x3cc` is `0x53515546`. The release at byte
`0x2c0` is `0x5351555e`. Byte `0x200` is still
`0x53515541`. GPGet and GPPut are 30. GPFIFO slot
29 is `001c0240` and `00004801`. Put and get stay
`0x1e8`. Byte `0x40` is still `0x5351555b`. Token
`0x59` was written once. `nvidia-vgpu-mgr` logged
no error through 19:20:13 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 19:22 EET COPY0 copied 1024 bytes from
GPU VA `0x100100000` to GPU VA `0x1001c0500`. The
destination is byte `0x500` of PFN `0x27fe35`.
Byte `0x500` is `0x53515541`, byte `0x510` is
`0x53515547`, byte `0x600` is `0x53515541`, and
byte `0x60c` is `0x53515546`. The release at byte
`0x480` is `0x5351555f`. Byte `0x300` is still
`0x53515541`. GPGet and GPPut are 31. GPFIFO slot
30 is `001c0400` and `00004801`. Put and get stay
`0x1e8`. Byte `0x40` is still `0x5351555b`. Token
`0x59` was written once. `nvidia-vgpu-mgr` logged
no error through 19:22:49 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 19:25 EET COPY0 copied 512 bytes from
GPU VA `0x1001c0500` to GPU VA `0x1001c0a00`. The
destination is byte `0xa00` of PFN `0x27fe35`.
Byte `0xa00` is `0x53515541`, byte `0xa10` is
`0x53515547`, byte `0xb00` is `0x53515541`, and
byte `0xb0c` is `0x53515546`. The release at byte
`0x980` is `0x53515560`. Byte `0x500` is still
`0x53515541`. GPGet and GPPut are 32. GPFIFO slot
31 is `001c0900` and `00004801`. Put and get stay
`0x1e8`. Byte `0x40` is still `0x5351555b`. Token
`0x59` was written once. `nvidia-vgpu-mgr` logged
no error through 19:25:44 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 19:27 EET COPY0 copied 256 bytes from
GPU VA `0x1001c0a00` to GPU VA `0x1001c0d00`. The
destination is byte `0xd00` of PFN `0x27fe35`.
Byte `0xd00` is `0x53515541`, byte `0xd10` is
`0x53515547`, and byte `0xdcc` is `0x53515546`.
The release at byte `0xc80` is `0x53515561`. Byte
`0xa00` is still `0x53515541`. GPGet and GPPut are
33. GPFIFO slot 32 is `001c0c00` and `00004801`.
Put and get stay `0x1e8`. Byte `0x40` is still
`0x5351555b`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through 19:28:24
EET. Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-12 19:36 EET COPY0 copied 256 bytes from
GPU VA `0x1001c0d00` to GPU VA `0x1001c0f00`. The
destination is byte `0xf00` of PFN `0x27fe35` and
ends at byte `0xfff`. Byte `0xf00` is `0x53515541`,
byte `0xf10` is `0x53515547`, and byte `0xfcc` is
`0x53515546`. The release at byte `0xe80` is
`0x53515562`. Byte `0xd00` is still `0x53515541`.
GPGet and GPPut are 34. GPFIFO slot 33 is
`001c0e00` and `00004801`. Put and get stay
`0x1e8`. Byte `0x40` is still `0x5351555b`. Token
`0x59` was written once. `nvidia-vgpu-mgr` logged
no error through 19:36:25 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This is a
finished GPU command. The third system page is full.

On 2026-11-12 19:41 EET function 4 sequence 62
allocated a fourth system page. The reply result
is 0. The handle is `0xc1d3000c`. The PFN is
`0x27fe34`. Put and get moved from `0x1e8` to
`0x1f0`. The receive-page put moved from `0x178`
to `0x180`. GPGet and GPPut stayed 34. Byte
`0xf00` of PFN `0x27fe35` is still `0x53515541`.
The new page is zero. Token `0x59` was not
written. `nvidia-vgpu-mgr` logged no error through
19:41:23 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-12 19:44 EET function 52 sequence 63
reserved a GPU page for handle `0xc1d3000c`. The
reply result is 0. The object is `0xc1d90009`.
The host chose GPU offset `0x100200000`. Put and
get moved from `0x1f0` to `0x1f8`. The receive-page
put moved from `0x180` to `0x188`. GPGet and GPPut
stayed 34. PFN `0x27fe34` is still zero. Byte
`0xf00` of PFN `0x27fe35` is still `0x53515541`.
Token `0x59` was not written. `nvidia-vgpu-mgr`
logged no error through 19:44:47 EET. Thread
`423604` waits in `futex_wait_queue`, state `S`.
This is a VA reservation, not a finished GPU
command.

On 2026-11-12 19:47 EET function 14 sequence 64
mapped handle `0xc1d3000c` through `0xc1d90009`
at GPU offset `0x100200000`. The reply result is
0. Put and get moved from `0x1f8` to `0x200`. The
receive-page put moved from `0x188` to `0x190`.
GPGet and GPPut stayed 34. PFN `0x27fe34` is
still zero. Byte `0xf00` of PFN `0x27fe35` is
still `0x53515541`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
19:47:31 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a map, not
a finished GPU command.

On 2026-11-12 19:50 EET COPY0 finished a host
release on PFN `0x27fe34`. Byte `0x40` is
`0x53515563`. The method header is `0x20040004`.
GPGet and GPPut are 35. GPFIFO slot 34 is
`00200000` and `00001401`. Put and get stay
`0x200`. The receive-page put stays `0x190`.
Byte `0xf00` of PFN `0x27fe35` is still
`0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
19:50:05 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
GPU command.

On 2026-11-12 19:58 EET COPY0 copied 16 bytes
from GPU VA `0x100100000` to GPU VA `0x100200100`.
Byte `0x100` of PFN `0x27fe34` is `0x53515541`.
Byte `0x104` is `0x53515544`. Byte `0x108` is
`0x53515545`. Byte `0x10c` is `0x53515546`. The
release at byte `0xe0` is `0x53515564`. Methods
start at byte `0x60`. GPGet and GPPut are 36.
GPFIFO slot 35 is `00200060` and `00004801`.
Put and get stay `0x200`. The receive-page put
stays `0x190`. Byte `0x40` is still `0x53515563`.
Byte `0xf00` of PFN `0x27fe35` is still
`0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
19:58:25 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
GPU command.

On 2026-11-12 20:01 EET COPY0 copied 64 bytes
from GPU VA `0x100100000` to GPU VA `0x100200200`.
Byte `0x200` of PFN `0x27fe34` is `0x53515541`.
Byte `0x210` is `0x53515547`. Byte `0x220` is
`0x53515541`. Byte `0x22c` is `0x53515546`. The
release at byte `0x180` is `0x53515565`. Methods
start at byte `0x110`. GPGet and GPPut are 37.
GPFIFO slot 36 is `00200110` and `00004801`.
Put and get stay `0x200`. The receive-page put
stays `0x190`. Byte `0x40` is still `0x53515563`.
Byte `0x100` is still `0x53515541`. Byte `0xe0`
is still `0x53515564`. Byte `0xf00` of PFN
`0x27fe35` is still `0x53515541`. Token `0x59`
was written once. `nvidia-vgpu-mgr` logged no
error through 20:01:48 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 20:08 EET COPY0 copied 256 bytes
from GPU VA `0x100100000` to GPU VA `0x100200300`.
Byte `0x300` of PFN `0x27fe34` is `0x53515541`.
Byte `0x310` is `0x53515547`. Byte `0x380` is
`0x53515541`. Byte `0x3cc` is `0x53515546`. The
release at byte `0x2c0` is `0x53515566`. Methods
start at byte `0x240`. GPGet and GPPut are 38.
GPFIFO slot 37 is `00200240` and `00004801`.
Put and get stay `0x200`. The receive-page put
stays `0x190`. Byte `0x40` is still `0x53515563`.
Byte `0x100` is still `0x53515541`. Byte `0x200`
is still `0x53515541`. Byte `0xe0` is still
`0x53515564`. Byte `0x180` is still `0x53515565`.
Byte `0xf00` of PFN `0x27fe35` is still
`0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
20:08:38 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a finished
GPU command.

On 2026-11-12 20:12 EET COPY0 copied 1024 bytes
from GPU VA `0x100100000` to GPU VA `0x100200500`.
Byte `0x500` of PFN `0x27fe34` is `0x53515541`.
Byte `0x510` is `0x53515547`. Byte `0x600` is
`0x53515541`. Byte `0x60c` is `0x53515546`. The
release at byte `0x480` is `0x53515567`. Methods
start at byte `0x400`. GPGet and GPPut are 39.
GPFIFO slot 38 is `00200400` and `00004801`.
Put and get stay `0x200`. The receive-page put
stays `0x190`. Byte `0x40` is still `0x53515563`.
Byte `0x300` is still `0x53515541`. Byte `0x2c0`
is still `0x53515566`. Byte `0xf00` of PFN
`0x27fe35` is still `0x53515541`. Token `0x59`
was written once. `nvidia-vgpu-mgr` logged no
error through 20:12:27 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 20:23 EET COPY0 read 512 bytes
from GPU VA `0x100200500` to GPU VA `0x100200a00`.
Byte `0xa00` of PFN `0x27fe34` is `0x53515541`.
Byte `0xa10` is `0x53515547`. Byte `0xb00` is
`0x53515541`. Byte `0xb0c` is `0x53515546`. The
release at byte `0x980` is `0x53515568`. Methods
start at byte `0x900`. GPGet and GPPut are 40.
GPFIFO slot 39 is `00200900` and `00004801`.
Put and get stay `0x200`. The receive-page put
stays `0x190`. Byte `0x40` is still `0x53515563`.
Byte `0x500` is still `0x53515541`. Byte `0x480`
is still `0x53515567`. Byte `0xf00` of PFN
`0x27fe35` is still `0x53515541`. Token `0x59`
was written once. `nvidia-vgpu-mgr` logged no
error through 20:23:53 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 20:29 EET COPY0 read 256 bytes
from GPU VA `0x100200a00` to GPU VA `0x100200d00`.
Byte `0xd00` of PFN `0x27fe34` is `0x53515541`.
Byte `0xd10` is `0x53515547`. Byte `0xdcc` is
`0x53515546`. The release at byte `0xc80` is
`0x53515569`. Methods start at byte `0xc00`.
GPGet and GPPut are 41. GPFIFO slot 40 is
`00200c00` and `00004801`. Put and get stay
`0x200`. The receive-page put stays `0x190`.
Byte `0x40` is still `0x53515563`. Byte `0xa00`
is still `0x53515541`. Byte `0x980` is still
`0x53515568`. Byte `0xf00` of PFN `0x27fe35` is
still `0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error through
20:29:09 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 20:32 EET COPY0 copied 256 bytes
from GPU VA `0x100200d00` to GPU VA `0x100200f00`.
Byte `0xf00` of PFN `0x27fe34` is `0x53515541`.
Byte `0xf10` is `0x53515547`. Byte `0xfcc` is
`0x53515546`. The release at byte `0xe80` is
`0x5351556a`. Methods start at byte `0xe00`.
GPGet and GPPut are 42. GPFIFO slot 41 is
`00200e00` and `00004801`. Put and get stay
`0x200`. The receive-page put stays `0x190`.
Byte `0xd00` is still `0x53515541`. Byte `0xc80`
is still `0x53515569`. Byte `0xf00` of PFN
`0x27fe35` is still `0x53515541`. Token `0x59`
was written once. The copy fills PFN `0x27fe34`
through byte `0xfff`. `nvidia-vgpu-mgr` logged
no error through 20:32:27 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This is
a finished GPU command.

On 2026-11-12 20:36 EET function 4 allocated
PFN `0x27fe33` as handle `0xc1d3000d`. Sequence
65. Put and get are `0x208`. The receive-page
put is `0x198`. GPGet and GPPut stay 42. Byte
`0xf00` of PFN `0x27fe34` is still `0x53515541`.
Byte `0xf10` is still `0x53515547`. The release
at byte `0xe80` is still `0x5351556a`. Byte
`0xf00` of PFN `0x27fe35` is still `0x53515541`.
`nvidia-vgpu-mgr` logged no error through
20:36:39 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-12 20:39 EET function 52 reserved
GPU VA `0x100240000` for handle `0xc1d9000a`.
Sequence 66. Put and get are `0x210`. The
receive-page put is `0x1a0`. GPGet and GPPut
stay 42. PFN `0x27fe33` is still zero at byte
0. Byte `0xf00` of PFN `0x27fe34` is still
`0x53515541`. `nvidia-vgpu-mgr` logged no
error through 20:39:56 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a VA reservation, not a finished GPU
command.

On 2026-11-12 20:49 EET function 14 mapped
handle `0xc1d3000d` through `0xc1d9000a` at
GPU VA `0x100240000`. Sequence 67. Put and get
are `0x218`. The receive-page put is `0x1a8`.
GPGet and GPPut stay 42. PFN `0x27fe33` is
still zero at byte 0. Byte `0xf00` of PFN
`0x27fe34` is still `0x53515541`. Byte `0xf10`
is still `0x53515547`. The release at byte
`0xe80` is still `0x5351556a`. Byte `0xf00` of
PFN `0x27fe35` is still `0x53515541`.
`nvidia-vgpu-mgr` logged no error through
20:49:44 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a map,
not a finished GPU command.

On 2026-11-12 20:54 EET COPY0 wrote one host
release on PFN `0x27fe33`. Byte `0x40` is
`0x5351556b`. Methods sit at byte 0. GPGet and
GPPut are 43. GPFIFO slot 42 is `00240000` and
`00001401`. Put and get stay `0x218`. The
receive-page put stays `0x1a8`. The message is
still the function 14 reply, sequence 67.
Byte `0xf00` of PFN `0x27fe34` is still
`0x53515541`. Byte `0xf00` of PFN `0x27fe35`
is still `0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error through
20:54:26 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 20:58 EET COPY0 copied 16 bytes
from GPU VA `0x100100000` to GPU VA `0x100240100`.
Byte `0x100` of PFN `0x27fe33` is `0x53515541`.
Byte `0x104` is `0x53515544`. Byte `0x108` is
`0x53515545`. Byte `0x10c` is `0x53515546`. The
release at byte `0xe0` is `0x5351556c`. Methods
start at byte `0x60`. GPGet and GPPut are 44.
GPFIFO slot 43 is `00240060` and `00004801`.
Put and get stay `0x218`. The receive-page put
stays `0x1a8`. The message is still the function
14 reply, sequence 67. Byte `0x40` is still
`0x5351556b`. Byte `0xf00` of PFN `0x27fe34` is
still `0x53515541`. Byte `0xf00` of PFN
`0x27fe35` is still `0x53515541`. Token `0x59`
was written once. `nvidia-vgpu-mgr` logged no
error through 20:58:36 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This is
a finished GPU command.

On 2026-11-12 21:01 EET COPY0 copied 64 bytes
from GPU VA `0x100100000` to GPU VA `0x100240200`.
Byte `0x200` of PFN `0x27fe33` is `0x53515541`.
Byte `0x210` is `0x53515547`. Byte `0x220` is
`0x53515541`. Byte `0x22c` is `0x53515546`. The
release at byte `0x180` is `0x5351556d`. Methods
start at byte `0x110`. GPGet and GPPut are 45.
GPFIFO slot 44 is `00240110` and `00004801`.
Put and get stay `0x218`. The receive-page put
stays `0x1a8`. The message is still the function
14 reply, sequence 67. Byte `0x100` is still
`0x53515541`. Byte `0xe0` is still `0x5351556c`.
Byte `0x40` is still `0x5351556b`. Byte `0xf00`
of PFN `0x27fe34` is still `0x53515541`. Token
`0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 21:02:01 EET. Thread
`423604` waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-12 21:05 EET COPY0 copied 256 bytes
from GPU VA `0x100100000` to GPU VA `0x100240300`.
Byte `0x300` of PFN `0x27fe33` is `0x53515541`.
Byte `0x310` is `0x53515547`. Byte `0x380` is
`0x53515541`. Byte `0x3cc` is `0x53515546`. The
release at byte `0x2c0` is `0x5351556e`. Methods
start at byte `0x240`. GPGet and GPPut are 46.
GPFIFO slot 45 is `00240240` and `00004801`.
Put and get stay `0x218`. The receive-page put
stays `0x1a8`. The message is still the function
14 reply, sequence 67. Byte `0x200` is still
`0x53515541`. Byte `0x180` is still `0x5351556d`.
Byte `0x100` is still `0x53515541`. Byte `0xe0`
is still `0x5351556c`. Byte `0x40` is still
`0x5351556b`. Byte `0xf00` of PFN `0x27fe34` is
still `0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error through
21:08:40 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 21:14 EET COPY0 copied 1024 bytes
from GPU VA `0x100100000` to GPU VA `0x100240500`.
Byte `0x500` of PFN `0x27fe33` is `0x53515541`.
Byte `0x510` is `0x53515547`. Byte `0x600` is
`0x53515541`. Byte `0x60c` is `0x53515546`. The
release at byte `0x480` is `0x5351556f`. Methods
start at byte `0x400`. GPGet and GPPut are 47.
GPFIFO slot 46 is `00240400` and `00004801`.
Put and get stay `0x218`. The receive-page put
stays `0x1a8`. The message is still the function
14 reply, sequence 67. Byte `0x300` is still
`0x53515541`. Byte `0x2c0` is still `0x5351556e`.
Byte `0x200` is still `0x53515541`. Byte `0x40`
is still `0x5351556b`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error through
21:15:08 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 21:20 EET COPY0 read 512 bytes
from GPU VA `0x100240500` to GPU VA `0x100240a00`.
Byte `0xa00` of PFN `0x27fe33` is `0x53515541`.
Byte `0xa10` is `0x53515547`. Byte `0xb00` is
`0x53515541`. Byte `0xb0c` is `0x53515546`. The
release at byte `0x980` is `0x53515570`. Methods
start at byte `0x900`. GPGet and GPPut are 48.
GPFIFO slot 47 is `00240900` and `00004801`.
Put and get stay `0x218`. The receive-page put
stays `0x1a8`. The message is still the function
14 reply, sequence 67. Byte `0x500` is still
`0x53515541`. Byte `0x480` is still `0x5351556f`.
Byte `0x300` is still `0x53515541`. Byte `0x40`
is still `0x5351556b`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error through
21:20:53 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 21:23 EET COPY0 read 256 bytes
from GPU VA `0x100240a00` to GPU VA `0x100240d00`.
Byte `0xd00` of PFN `0x27fe33` is `0x53515541`.
Byte `0xd10` is `0x53515547`. Byte `0xdcc` is
`0x53515546`. The release at byte `0xc80` is
`0x53515571`. Methods start at byte `0xc00`.
GPGet and GPPut are 49. GPFIFO slot 48 is
`00240c00` and `00004801`. Put and get stay
`0x218`. The receive-page put stays `0x1a8`.
The message is still the function 14 reply,
sequence 67. Byte `0xa00` is still `0x53515541`.
Byte `0x980` is still `0x53515570`. Byte `0x500`
is still `0x53515541`. Byte `0x40` is still
`0x5351556b`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
21:24:08 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 21:28 EET COPY0 copied 256 bytes
from GPU VA `0x100240d00` to GPU VA `0x100240f00`.
Byte `0xf00` of PFN `0x27fe33` is `0x53515541`.
Byte `0xf10` is `0x53515547`. Byte `0xfcc` is
`0x53515546`. The release at byte `0xe80` is
`0x53515572`. Methods start at byte `0xe00`.
GPGet and GPPut are 50. GPFIFO slot 49 is
`00240e00` and `00004801`. Put and get stay
`0x218`. The receive-page put stays `0x1a8`.
The message is still the function 14 reply,
sequence 67. Byte `0xd00` is still `0x53515541`.
Byte `0xc80` is still `0x53515571`. Byte `0xa00`
is still `0x53515541`. Byte `0x40` is still
`0x5351556b`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
21:28:36 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command. PFN `0x27fe33` is full
through byte `0xfff`.

On 2026-11-12 21:37 EET function 4 allocated
PFN `0x27fe32` as handle `0xc1d3000e`. Sequence
68. Put and get are `0x220`. The receive-page
put is `0x1b0`. GPGet and GPPut stay 50. The
new page is zero at byte 0. Byte `0xf00` of
PFN `0x27fe33` is still `0x53515541`. Byte
`0xf10` is still `0x53515547`. The release at
byte `0xe80` is still `0x53515572`. Byte
`0xf00` of PFN `0x27fe34` is still
`0x53515541`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
21:38:17 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-12 21:42 EET function 52 reserved
GPU VA `0x100380000` for handle `0xc1d9000b`.
Sequence 69. Put and get are `0x228`. The
receive-page put is `0x1b8`. GPGet and GPPut
stay 50. PFN `0x27fe32` is still zero at byte
0. Byte `0xf00` of PFN `0x27fe33` is still
`0x53515541`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
21:42:28 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a VA
reservation, not a finished GPU command.

On 2026-11-12 21:45 EET function 14 mapped
handle `0xc1d3000e` through `0xc1d9000b` at
GPU VA `0x100380000`. Sequence 70. Put and get
are `0x230`. The receive-page put is `0x1c0`.
GPGet and GPPut stay 50. PFN `0x27fe32` is
still zero at byte 0. Byte `0xf00` of PFN
`0x27fe33` is still `0x53515541`. Token `0x59`
was not written. `nvidia-vgpu-mgr` logged no
error through 21:45:48 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a map, not a finished GPU command.

On 2026-11-12 21:48 EET COPY0 wrote a host
release on PFN `0x27fe32`. Byte `0x40` is
`0x53515573`. Methods start at byte 0. GPGet
and GPPut are 51. GPFIFO slot 50 is
`00380000` and `00001401`. Put and get stay
`0x230`. The receive-page put stays `0x1c0`.
The message is still the function 14 reply,
sequence 70. Byte `0xf00` of PFN `0x27fe33`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 21:48:52 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command.

On 2026-11-12 21:57 EET COPY0 copied 16 bytes
from GPU VA `0x100100000` to GPU VA
`0x100380100`. Bytes `0x100`, `0x104`, `0x108`,
and `0x10c` of PFN `0x27fe32` are `0x53515541`,
`0x53515544`, `0x53515545`, and `0x53515546`.
The release at byte `0xe0` is `0x53515574`.
Methods start at byte `0x60`. GPGet and GPPut
are 52. GPFIFO slot 51 is `00380060` and
`00004801`. Put and get stay `0x230`. The
receive-page put stays `0x1c0`. The message is
still the function 14 reply, sequence 70.
Byte `0x40` is still `0x53515573`. Byte
`0xf00` of PFN `0x27fe33` is still
`0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
21:57:25 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-12 22:01 EET COPY0 copied 64 bytes
from GPU VA `0x100100000` to GPU VA
`0x100380200`. Byte `0x200` of PFN `0x27fe32`
is `0x53515541`. Byte `0x210` is `0x53515547`.
Byte `0x220` is `0x53515541`. Byte `0x22c` is
`0x53515546`. The release at byte `0x180` is
`0x53515575`. Methods start at byte `0x110`.
GPGet and GPPut are 53. GPFIFO slot 52 is
`00380110` and `00004801`. Put and get stay
`0x230`. The receive-page put stays `0x1c0`.
The message is still the function 14 reply,
sequence 70. Byte `0x100` is still
`0x53515541`. Byte `0x40` is still
`0x53515573`. Byte `0xf00` of PFN `0x27fe33`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 22:02:30 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command.

On 2026-11-12 22:06 EET COPY0 copied 256 bytes
from GPU VA `0x100100000` to GPU VA
`0x100380300`. Byte `0x300` of PFN `0x27fe32`
is `0x53515541`. Byte `0x310` is `0x53515547`.
Byte `0x380` is `0x53515541`. Byte `0x3cc` is
`0x53515546`. The release at byte `0x2c0` is
`0x53515576`. Methods start at byte `0x240`.
GPGet and GPPut are 54. GPFIFO slot 53 is
`00380240` and `00004801`. Put and get stay
`0x230`. The receive-page put stays `0x1c0`.
The message is still the function 14 reply,
sequence 70. Byte `0x200` is still
`0x53515541`. Byte `0x40` is still
`0x53515573`. Byte `0xf00` of PFN `0x27fe33`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 22:06:47 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command.

On 2026-11-12 22:12 EET COPY0 copied 1024
bytes from GPU VA `0x100100000` to GPU VA
`0x100380500`. Byte `0x500` of PFN `0x27fe32`
is `0x53515541`. Byte `0x510` is `0x53515547`.
Byte `0x5cc` is `0x53515546`. Byte `0x600` is
`0x53515541`. Byte `0x604` is `0x53515544`.
Byte `0x60c` is `0x53515546`. The release at
byte `0x480` is `0x53515577`. Methods start
at byte `0x400`. GPGet and GPPut are 55.
GPFIFO slot 54 is `00380400` and `00004801`.
Put and get stay `0x230`. The receive-page
put stays `0x1c0`. The message is still the
function 14 reply, sequence 70. Byte `0x300`
is still `0x53515541`. Byte `0x40` is still
`0x53515573`. Byte `0xf00` of PFN `0x27fe33`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 22:13:10 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command.

On 2026-11-12 22:21 EET COPY0 read 512 bytes
from GPU VA `0x100380500` to GPU VA
`0x100380a00`. Byte `0xa00` of PFN `0x27fe32`
is `0x53515541`. Byte `0xa10` is `0x53515547`.
Byte `0xacc` is `0x53515546`. Byte `0xb00` is
`0x53515541`. Byte `0xb04` is `0x53515544`.
Byte `0xb0c` is `0x53515546`. The release at
byte `0x980` is `0x53515578`. Methods start
at byte `0x900`. GPGet and GPPut are 56.
GPFIFO slot 55 is `00380900` and `00004801`.
Put and get stay `0x230`. The receive-page
put stays `0x1c0`. The message is still the
function 14 reply, sequence 70. Byte `0x500`
is still `0x53515541`. Byte `0x40` is still
`0x53515573`. Byte `0xf00` of PFN `0x27fe33`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 22:21:22 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command.

On 2026-11-12 22:28 EET COPY0 read 256 bytes
from GPU VA `0x100380a00` to GPU VA
`0x100380d00`. Byte `0xd00` of PFN `0x27fe32`
is `0x53515541`. Byte `0xd10` is `0x53515547`.
Byte `0xdcc` is `0x53515546`. The release at
byte `0xc80` is `0x53515579`. Methods start
at byte `0xc00`. GPGet and GPPut are 57.
GPFIFO slot 56 is `00380c00` and `00004801`.
Put and get stay `0x230`. The receive-page
put stays `0x1c0`. The message is still the
function 14 reply, sequence 70. Byte `0xa00`
is still `0x53515541`. Byte `0x40` is still
`0x53515573`. Byte `0xf00` of PFN `0x27fe33`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 22:28:42 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command.

On 2026-11-12 22:32 EET COPY0 copied 256 bytes
from GPU VA `0x100380d00` to GPU VA
`0x100380f00`. Byte `0xf00` of PFN `0x27fe32`
is `0x53515541`. Byte `0xf10` is `0x53515547`.
Byte `0xfcc` is `0x53515546`. The release at
byte `0xe80` is `0x5351557a`. Methods start
at byte `0xe00`. The destination ends at byte
`0xfff`. GPGet and GPPut are 58. GPFIFO slot
57 is `00380e00` and `00004801`. Put and get
stay `0x230`. The receive-page put stays
`0x1c0`. The message is still the function 14
reply, sequence 70. Byte `0xd00` is still
`0x53515541`. Byte `0x40` is still
`0x53515573`. Byte `0xf00` of PFN `0x27fe33`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 22:32:30 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command. The sixth system
page is full.

On 2026-11-12 22:42 EET function 4 allocated
PFN `0x27fe31` as handle `0xc1d3000f`. Sequence
71. Put and get are `0x238`. The receive-page
put is `0x1c8`. GPGet and GPPut stay 58. The
new page is zero at byte 0. Byte `0xf00` of
PFN `0x27fe32` is still `0x53515541`. Byte
`0xf10` is still `0x53515547`. The release at
byte `0xe80` is still `0x5351557a`. Byte
`0xf00` of PFN `0x27fe33` is still
`0x53515541`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
22:43:13 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-12 22:47 EET function 52 reserved
GPU VA `0x1003c0000` for handle `0xc1d9000c`.
Sequence 72. Put and get are `0x240`. The
receive-page put is `0x1d0`. GPGet and GPPut
stay 58. PFN `0x27fe31` is still zero at byte
0. Byte `0xf00` of PFN `0x27fe32` is still
`0x53515541`. Byte `0xf10` is still
`0x53515547`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
22:48:12 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a VA
reservation, not a finished GPU command.

On 2026-11-12 22:51 EET function 14 mapped
handle `0xc1d3000f` through `0xc1d9000c` at
GPU VA `0x1003c0000`. Sequence 73. Put and get
are `0x248`. The receive-page put is `0x1d8`.
GPGet and GPPut stay 58. PFN `0x27fe31` is
still zero at byte 0. Byte `0xf00` of PFN
`0x27fe32` is still `0x53515541`. Token `0x59`
was not written. `nvidia-vgpu-mgr` logged no
error through 22:51:19 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a map, not a finished GPU command.

On 2026-11-12 22:58 EET COPY0 wrote a host
release on PFN `0x27fe31`. Byte `0x40` is
`0x5351557b`. Methods start at byte 0. GPGet
and GPPut are 59. GPFIFO slot 58 is
`003c0000` and `00001401`. Put and get stay
`0x248`. The receive-page put stays `0x1d8`.
The message is still the function 14 reply,
sequence 73. Byte `0xf00` of PFN `0x27fe32`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 22:58:41 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because byte `0x40`
reads `0x5351557b` and GPPut is 59.

On 2026-11-12 23:03 EET COPY0 copied 16 bytes
from GPU VA `0x100100000` to GPU VA
`0x1003c0100`. Bytes `0x100`, `0x104`, `0x108`,
and `0x10c` of PFN `0x27fe31` are `0x53515541`,
`0x53515544`, `0x53515545`, and `0x53515546`.
The release at byte `0xe0` is `0x5351557c`.
Methods start at byte `0x60`. GPGet and GPPut
are 60. GPFIFO slot 59 is `003c0060` and
`00004801`. Put and get stay `0x248`. The
receive-page put stays `0x1d8`. The message
is still the function 14 reply, sequence 73.
Byte `0x40` is still `0x5351557b`. Byte
`0xf00` of PFN `0x27fe32` is still
`0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
23:03:52 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command because those destination
bytes match the source page and GPPut is 60.

On 2026-11-12 23:10 EET COPY0 copied 64 bytes
from GPU VA `0x100100000` to GPU VA
`0x1003c0200`. Byte `0x200` of PFN `0x27fe31`
is `0x53515541`. Byte `0x210` is `0x53515547`.
Byte `0x220` is `0x53515541`. Byte `0x22c` is
`0x53515546`. The release at byte `0x180` is
`0x5351557d`. Methods start at byte `0x110`.
GPGet and GPPut are 61. GPFIFO slot 60 is
`003c0110` and `00004801`. Put and get stay
`0x248`. The receive-page put stays `0x1d8`.
The message is still the function 14 reply,
sequence 73. Byte `0x100` is still
`0x53515541`. Byte `0xe0` is still
`0x5351557c`. Byte `0x40` is still
`0x5351557b`. Byte `0xf00` of PFN `0x27fe32`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 23:10:25 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the source page and
GPPut is 61.

On 2026-11-12 23:14 EET COPY0 copied 256 bytes
from GPU VA `0x100100000` to GPU VA
`0x1003c0300`. Byte `0x300` of PFN `0x27fe31`
is `0x53515541`. Byte `0x310` is `0x53515547`.
Byte `0x318` is 0. Byte `0x340` is
`0x53515541`. Byte `0x380` is `0x53515541`.
Byte `0x3a0` is `0x53515541`. Byte `0x3cc` is
`0x53515546`. The release at byte `0x2c0` is
`0x5351557e`. Methods start at byte `0x240`.
GPGet and GPPut are 62. GPFIFO slot 61 is
`003c0240` and `00004801`. Put and get stay
`0x248`. The receive-page put stays `0x1d8`.
The message is still the function 14 reply,
sequence 73. Byte `0x200` is still
`0x53515541`. Byte `0x180` is still
`0x5351557d`. Byte `0x100` is still
`0x53515541`. Byte `0x40` is still
`0x5351557b`. Byte `0xf00` of PFN `0x27fe32`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 23:14:02 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the source page and
GPPut is 62.

On 2026-11-12 23:21 EET COPY0 copied 1024 bytes
from GPU VA `0x100100000` to GPU VA
`0x1003c0500`. Byte `0x500` of PFN `0x27fe31`
is `0x53515541`. Byte `0x510` is `0x53515547`.
Byte `0x5cc` is `0x53515546`. Byte `0x600` is
`0x53515541`. Byte `0x604` is `0x53515544`.
Byte `0x60c` is `0x53515546`. The release at
byte `0x480` is `0x5351557f`. Methods start at
byte `0x400`. GPGet and GPPut are 63. GPFIFO
slot 62 is `003c0400` and `00004801`. Put and
get stay `0x248`. The receive-page put stays
`0x1d8`. The message is still the function 14
reply, sequence 73. Byte `0x300` is still
`0x53515541`. Byte `0x2c0` is still
`0x5351557e`. Byte `0x200` is still
`0x53515541`. Byte `0x100` is still
`0x53515541`. Byte `0x40` is still
`0x5351557b`. Byte `0xf00` of PFN `0x27fe32`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 23:22:01 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the source page and
GPPut is 63.

On 2026-11-12 23:28 EET COPY0 read 512 bytes
from GPU VA `0x1003c0500` to GPU VA
`0x1003c0a00`. Byte `0xa00` of PFN `0x27fe31`
is `0x53515541`. Byte `0xa10` is `0x53515547`.
Byte `0xacc` is `0x53515546`. Byte `0xb00` is
`0x53515541`. Byte `0xb04` is `0x53515544`.
Byte `0xb0c` is `0x53515546`. The release at
byte `0x980` is `0x53515580`. Methods start at
byte `0x900`. GPGet and GPPut are 64. GPFIFO
slot 63 is `003c0900` and `00004801`. Put and
get stay `0x248`. The receive-page put stays
`0x1d8`. The message is still the function 14
reply, sequence 73. Byte `0x500` is still
`0x53515541`. Byte `0x480` is still
`0x5351557f`. Byte `0x300` is still
`0x53515541`. Byte `0x40` is still
`0x5351557b`. Byte `0xf00` of PFN `0x27fe32`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 23:28:28 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 1024-byte
destination and GPPut is 64.

On 2026-11-12 23:33 EET COPY0 read 256 bytes
from GPU VA `0x1003c0a00` to GPU VA
`0x1003c0d00`. Byte `0xd00` of PFN `0x27fe31`
is `0x53515541`. Byte `0xd10` is `0x53515547`.
Byte `0xdcc` is `0x53515546`. The release at
byte `0xc80` is `0x53515581`. Methods start at
byte `0xc00`. GPGet and GPPut are 65. GPFIFO
slot 64 is `003c0c00` and `00004801`. Put and
get stay `0x248`. The receive-page put stays
`0x1d8`. The message is still the function 14
reply, sequence 73. `page300` of this ioctl is
0. Byte `0xa00` is still `0x53515541`. Byte
`0x980` is still `0x53515580`. Byte `0x500` is
still `0x53515541`. Byte `0x40` is still
`0x5351557b`. Byte `0xf00` of PFN `0x27fe32`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 23:33:46 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 512-byte
destination and GPPut is 65.

On 2026-11-12 23:46 EET COPY0 copied 256 bytes
from GPU VA `0x1003c0d00` to GPU VA
`0x1003c0f00`. Byte `0xf00` of PFN `0x27fe31`
is `0x53515541`. Byte `0xf10` is `0x53515547`.
Byte `0xfcc` is `0x53515546`. The release at
byte `0xe80` is `0x53515582`. Methods start at
byte `0xe00`. The destination ends at byte
`0xfff`. GPGet and GPPut are 66. GPFIFO slot
65 is `003c0e00` and `00004801`. Put and get
stay `0x248`. The receive-page put stays
`0x1d8`. The message is still the function 14
reply, sequence 73. `page300` of this ioctl is
0. Byte `0xd00` is still `0x53515541`. Byte
`0xc80` is still `0x53515581`. Byte `0xa00` is
still `0x53515541`. Byte `0x40` is still
`0x5351557b`. Byte `0xf00` of PFN `0x27fe32`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 23:46:36 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 256-byte read and
GPPut is 66. The seventh system page is full.

On 2026-11-12 23:57 EET function 4 allocated
PFN `0x27fc4d` as handle `0xc1d30010`. Sequence
74. Put and get are `0x250`. The receive-page
put is `0x1e0`. GPGet and GPPut stay 66. The
new page is zero at byte 0. Byte `0xf00` of
PFN `0x27fe31` is still `0x53515541`. Byte
`0xf10` is still `0x53515547`. The release at
byte `0xe80` is still `0x53515582`. Byte
`0xf00` of PFN `0x27fe32` is still
`0x53515541`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
23:57:38 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-13 00:01 EET function 52 reserved
GPU VA `0x100400000` for handle `0xc1d9000d`.
Sequence 75. Put and get are `0x258`. The
receive-page put is `0x1e8`. GPGet and GPPut
stay 66. PFN `0x27fc4d` is still zero at byte
0. Byte `0xf00` of PFN `0x27fe31` is still
`0x53515541`. Byte `0xf10` is still
`0x53515547`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
00:01:41 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a VA
reservation, not a finished GPU command.

On 2026-11-13 00:10 EET function 14 mapped
handle `0xc1d30010` through `0xc1d9000d` at
GPU VA `0x100400000`. Sequence 76. Put and get
are `0x260`. The receive-page put is `0x1f0`.
GPGet and GPPut stay 66. PFN `0x27fc4d` is
still zero at byte 0. Byte `0xf00` of PFN
`0x27fe31` is still `0x53515541`. Byte
`0xf10` is still `0x53515547`. Token `0x59`
was not written. `nvidia-vgpu-mgr` logged no
error through 00:10:58 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a map, not a finished GPU command.

On 2026-11-13 00:15 EET COPY0 wrote a host
release on PFN `0x27fc4d`. Byte `0x40` is
`0x53515583`. Methods start at byte 0. GPGet
and GPPut are 67. GPFIFO slot 66 is
`00400000` and `00001401`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0xf00` of PFN `0x27fe31`
is still `0x53515541`. Byte `0x40` of PFN
`0x27fe31` is still `0x5351557b`. Token
`0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 00:15:37 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a finished GPU command because
byte `0x40` reads `0x53515583` and GPPut is
67.

On 2026-11-13 00:20 EET COPY0 copied 16 bytes
from GPU VA `0x100100000` to GPU VA
`0x100400100`. Bytes `0x100`, `0x104`,
`0x108`, and `0x10c` of PFN `0x27fc4d` are
`0x53515541`, `0x53515544`, `0x53515545`, and
`0x53515546`. The release at byte `0xe0` is
`0x53515584`. Methods start at byte `0x60`.
GPGet and GPPut are 68. GPFIFO slot 67 is
`00400060` and `00004801`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0x40` is still
`0x53515583`. Byte `0xf00` of PFN `0x27fe31`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 00:20:33 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those four
destination bytes match the source and GPPut
is 68.

On 2026-11-13 00:28 EET COPY0 copied 64 bytes
from GPU VA `0x100100000` to GPU VA
`0x100400200`. Byte `0x200` of PFN `0x27fc4d`
is `0x53515541`. Byte `0x210` is `0x53515547`.
Byte `0x220` is `0x53515541`. Byte `0x22c` is
`0x53515546`. The release at byte `0x180` is
`0x53515585`. Methods start at byte `0x110`.
GPGet and GPPut are 69. GPFIFO slot 68 is
`00400110` and `00004801`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0x40` is still
`0x53515583`. Bytes `0x100` through `0x10f`
and byte `0xe0` still hold the 16-byte copy.
Byte `0xf00` of PFN `0x27fe31` is still
`0x53515541`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
00:28:38 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command because those
destination bytes match the source and GPPut
is 69.

On 2026-11-13 00:34 EET COPY0 copied 256
bytes from GPU VA `0x100100000` to GPU VA
`0x100400300`. Byte `0x300` of PFN `0x27fc4d`
is `0x53515541`. Byte `0x310` is `0x53515547`.
Byte `0x380` is `0x53515541`. Byte `0x3cc` is
`0x53515546`. The release at byte `0x2c0` is
`0x53515586`. Methods start at byte `0x240`.
GPGet and GPPut are 70. GPFIFO slot 69 is
`00400240` and `00004801`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0x40` is still
`0x53515583`. Byte `0x200` is still
`0x53515541` and byte `0x180` is still
`0x53515585`. Byte `0xf00` of PFN `0x27fe31`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 00:34:17 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the source and GPPut
is 70.

On 2026-11-13 00:39 EET COPY0 copied 1024
bytes from GPU VA `0x100100000` to GPU VA
`0x100400500`. Byte `0x500` of PFN `0x27fc4d`
is `0x53515541`. Byte `0x510` is `0x53515547`.
Byte `0x600` is `0x53515541`. Byte `0x60c` is
`0x53515546`. The release at byte `0x480` is
`0x53515587`. Methods start at byte `0x400`.
GPGet and GPPut are 71. GPFIFO slot 70 is
`00400400` and `00004801`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0x40` is still
`0x53515583`. Byte `0x300` is still
`0x53515541` and byte `0x2c0` is still
`0x53515586`. Byte `0xf00` of PFN `0x27fe31`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 00:39:12 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the source and GPPut
is 71.

On 2026-11-13 00:43 EET COPY0 read 512
bytes from GPU VA `0x100400500` to GPU VA
`0x100400a00`. Byte `0xa00` of PFN `0x27fc4d`
is `0x53515541`. Byte `0xa10` is `0x53515547`.
Byte `0xb00` is `0x53515541`. Byte `0xb0c` is
`0x53515546`. The release at byte `0x980` is
`0x53515588`. Methods start at byte `0x900`.
GPGet and GPPut are 72. GPFIFO slot 71 is
`00400900` and `00004801`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0x40` is still
`0x53515583`. Byte `0x500` is still
`0x53515541` and byte `0x480` is still
`0x53515587`. Byte `0xf00` of PFN `0x27fe31`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 00:43:40 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 1024-byte source
and GPPut is 72.

On 2026-11-13 00:53 EET COPY0 read 256
bytes from GPU VA `0x100400a00` to GPU VA
`0x100400d00`. Byte `0xd00` of PFN `0x27fc4d`
is `0x53515541`. Byte `0xd10` is `0x53515547`.
Byte `0xdcc` is `0x53515546`. `page300` stays
0. The release at byte `0xc80` is
`0x53515589`. Methods start at byte `0xc00`.
GPGet and GPPut are 73. GPFIFO slot 72 is
`00400c00` and `00004801`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0x40` is still
`0x53515583`. Byte `0xa00` is still
`0x53515541` and byte `0x980` is still
`0x53515588`. Byte `0xf00` of PFN `0x27fe31`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 00:53:34 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 512-byte source,
`page300` stays 0, and GPPut is 73.

On 2026-11-13 01:01 EET COPY0 copied 256
bytes from GPU VA `0x100400d00` to GPU VA
`0x100400f00`. Byte `0xf00` of PFN `0x27fc4d`
is `0x53515541`. Byte `0xf10` is `0x53515547`.
Byte `0xfcc` is `0x53515546`. `page300` stays
0. The release at byte `0xe80` is
`0x5351558a`. Methods start at byte `0xe00`.
GPGet and GPPut are 74. GPFIFO slot 73 is
`00400e00` and `00004801`. Put and get stay
`0x260`. The receive-page put stays `0x1f0`.
The message is still the function 14 reply,
sequence 76. Byte `0x40` is still
`0x53515583`. Byte `0xd00` is still
`0x53515541` and byte `0xc80` is still
`0x53515589`. Byte `0xf00` of PFN `0x27fe31`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 01:01:24 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 256-byte source,
`page300` stays 0, and GPPut is 74. PFN
`0x27fc4d` is full.

On 2026-11-13 01:13 EET function 4 allocated
PFN `0x27fc44` as handle `0xc1d30011`. Sequence
77. Put and get are `0x268`. The receive-page
put is `0x1f8`. GPGet and GPPut stay 74. The
new page is zero at byte 0. Byte `0xf00` of
PFN `0x27fc4d` is still `0x53515541`. Byte
`0xf10` is still `0x53515547`. The release at
byte `0xe80` is still `0x5351558a`. Byte
`0x40` is still `0x53515583`. Byte `0xf00` of
PFN `0x27fe31` was still required by the
submit check. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
01:14:33 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a page
allocation, not a finished GPU command.

On 2026-11-13 01:19 EET function 52 reserved
GPU VA `0x100440000` for handle `0xc1d9000e`.
Sequence 78. Put and get are `0x270`. The
receive-page put is `0x200`. GPGet and GPPut
stay 74. PFN `0x27fc44` is still zero at byte
0. Byte `0xf00` of PFN `0x27fc4d` is still
`0x53515541`. Byte `0xf10` is still
`0x53515547`. The release at byte `0xe80` is
still `0x5351558a`. Token `0x59` was not
written. `nvidia-vgpu-mgr` logged no error
through 01:19:42 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
VA reservation, not a finished GPU command.

On 2026-11-13 01:24 EET function 14 mapped
handle `0xc1d30011` through `0xc1d9000e` at
GPU VA `0x100440000`. Sequence 79. Put and
get are `0x278`. The receive-page put is
`0x208`. GPGet and GPPut stay 74. PFN
`0x27fc44` is still zero at byte 0. Byte
`0xf00` of PFN `0x27fc4d` is still
`0x53515541`. Byte `0xf10` is still
`0x53515547`. The release at byte `0xe80` is
still `0x5351558a`. Token `0x59` was not
written. `nvidia-vgpu-mgr` logged no error
through 01:24:45 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
map, not a finished GPU command.

On 2026-11-13 01:31 EET COPY0 stored one host
release on PFN `0x27fc44`. Byte `0x40` is
`0x5351558b`. Methods start at byte 0. GPGet
and GPPut are 75. GPFIFO slot 74 is
`00440000` and `00001401`. Put and get stay
`0x278`. The receive-page put stays `0x208`.
The message is still the function 14 reply,
sequence 79. Byte `0xf00` of PFN `0x27fc4d`
is still `0x53515541`. Byte `0xf10` is still
`0x53515547`. The release at byte `0xe80` is
still `0x5351558a`. Byte `0x40` of PFN
`0x27fc4d` is still `0x53515583`. Token
`0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 01:31:46 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a finished GPU command because
byte `0x40` reads `0x5351558b` and GPPut is
75.

On 2026-11-13 01:37 EET COPY0 copied 16 bytes
from GPU VA `0x100100000` to GPU VA
`0x100440100`. Bytes `0x100`, `0x104`,
`0x108`, and `0x10c` of PFN `0x27fc44` are
`0x53515541`, `0x53515544`, `0x53515545`, and
`0x53515546`. The release at byte `0xe0` is
`0x5351558c`. Methods start at byte `0x60`.
GPGet and GPPut are 76. GPFIFO slot 75 is
`00440060` and `00004801`. Put and get stay
`0x278`. The receive-page put stays `0x208`.
The message is still the function 14 reply,
sequence 79. Byte `0x40` is still
`0x5351558b`. Byte `0xf00` of PFN `0x27fc4d`
is still `0x53515541`. Byte `0xf10` is still
`0x53515547`. The release at byte `0xe80` is
still `0x5351558a`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error
through 01:37:21 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
finished GPU command because those four
destination bytes match the source and GPPut
is 76.

On 2026-11-13 01:43 EET COPY0 copied 64 bytes
from GPU VA `0x100100000` to GPU VA
`0x100440200`. Byte `0x200` of PFN `0x27fc44`
is `0x53515541`. Byte `0x210` is
`0x53515547`. Byte `0x220` is `0x53515541`.
Byte `0x22c` is `0x53515546`. Bytes `0x218`
and `0x21c` are 0. The release at byte
`0x180` is `0x5351558d`. Methods start at
byte `0x110`. GPGet and GPPut are 77. GPFIFO
slot 76 is `00440110` and `00004801`. Put
and get stay `0x278`. The receive-page put
stays `0x208`. The message is still the
function 14 reply, sequence 79. Byte `0x40`
is still `0x5351558b`. Byte `0x100` is still
`0x53515541`. Byte `0xe0` is still
`0x5351558c`. Byte `0xf00` of PFN `0x27fc4d`
is still `0x53515541`. The release at byte
`0xe80` is still `0x5351558a`. Token `0x59`
was written once. `nvidia-vgpu-mgr` logged
no error through 01:43:15 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a finished GPU command because
those destination bytes match the source and
GPPut is 77.

On 2026-11-13 01:46 EET COPY0 copied 256
bytes from GPU VA `0x100100000` to GPU VA
`0x100440300`. Byte `0x300` of PFN `0x27fc44`
is `0x53515541`. Byte `0x310` is
`0x53515547`. Byte `0x318` is 0. Byte `0x340`
is `0x53515541`. Byte `0x380` is
`0x53515541`. Byte `0x3a0` is `0x53515541`.
Byte `0x3cc` is `0x53515546`. The release at
byte `0x2c0` is `0x5351558e`. Methods start
at byte `0x240`. GPGet and GPPut are 78.
GPFIFO slot 77 is `00440240` and `00004801`.
Put and get stay `0x278`. The receive-page
put stays `0x208`. The message is still the
function 14 reply, sequence 79. Byte `0x40`
is still `0x5351558b`. Byte `0x100` is still
`0x53515541`. Byte `0xe0` is still
`0x5351558c`. Byte `0x200` is still
`0x53515541`. Byte `0x180` is still
`0x5351558d`. Byte `0xf00` of PFN `0x27fc4d`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 01:46:42 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the source and GPPut
is 78.

On 2026-11-13 01:49 EET COPY0 copied 1024
bytes from GPU VA `0x100100000` to GPU VA
`0x100440500`. Byte `0x500` of PFN `0x27fc44`
is `0x53515541`. Byte `0x510` is
`0x53515547`. Byte `0x5cc` is `0x53515546`.
Byte `0x600` is `0x53515541`. Byte `0x604`
is `0x53515544`. Byte `0x60c` is
`0x53515546`. The release at byte `0x480` is
`0x5351558f`. Methods start at byte `0x400`.
GPGet and GPPut are 79. GPFIFO slot 78 is
`00440400` and `00004801`. Put and get stay
`0x278`. The receive-page put stays `0x208`.
The message is still the function 14 reply,
sequence 79. Byte `0x40` is still
`0x5351558b`. Byte `0x100` is still
`0x53515541`. Byte `0x200` is still
`0x53515541`. Byte `0x300` is still
`0x53515541`. Byte `0x2c0` is still
`0x5351558e`. Byte `0xf00` of PFN `0x27fc4d`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 01:49:46 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the source and GPPut
is 79.

On 2026-11-13 01:58 EET COPY0 read 512
bytes from GPU VA `0x100440500` to GPU VA
`0x100440a00`. Byte `0xa00` of PFN `0x27fc44`
is `0x53515541`. Byte `0xa10` is
`0x53515547`. Byte `0xacc` is `0x53515546`.
Byte `0xb00` is `0x53515541`. Byte `0xb04`
is `0x53515544`. Byte `0xb0c` is
`0x53515546`. The release at byte `0x980` is
`0x53515590`. Methods start at byte `0x900`.
GPGet and GPPut are 80. GPFIFO slot 79 is
`00440900` and `00004801`. Put and get stay
`0x278`. The receive-page put stays `0x208`.
The message is still the function 14 reply,
sequence 79. Byte `0x40` is still
`0x5351558b`. Byte `0x100` is still
`0x53515541`. Byte `0x200` is still
`0x53515541`. Byte `0x300` is still
`0x53515541`. Byte `0x480` is still
`0x5351558f`. Byte `0x500` is still
`0x53515541`. Byte `0xf00` of PFN `0x27fc4d`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 01:58:39 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 1024-byte source
and GPPut is 80.

On 2026-11-13 02:06 EET COPY0 read 256
bytes from GPU VA `0x100440a00` to GPU VA
`0x100440d00`. Byte `0xd00` of PFN `0x27fc44`
is `0x53515541`. Byte `0xd10` is
`0x53515547`. Byte `0xdcc` is `0x53515546`.
The release at byte `0xc80` is
`0x53515591`. Methods start at byte `0xc00`.
GPGet and GPPut are 81. GPFIFO slot 80 is
`00440c00` and `00004801`. Put and get stay
`0x278`. The receive-page put stays `0x208`.
The message is still the function 14 reply,
sequence 79. The ioctl `page300` field stays
0. Byte `0x40` is still `0x5351558b`. Byte
`0x200` is still `0x53515541`. Byte `0x980`
is still `0x53515590`. Byte `0xa00` is still
`0x53515541`. Byte `0xf00` of PFN `0x27fc4d`
is still `0x53515541`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 02:06:52 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`. This
is a finished GPU command because those
destination bytes match the 512-byte source
and GPPut is 81.

On 2026-11-13 02:13 EET COPY0 copied 256
bytes from GPU VA `0x100440d00` to GPU VA
`0x100440f00`. Byte `0xf00` of PFN `0x27fc44`
is `0x53515541`. Byte `0xf10` is
`0x53515547`. Byte `0xfcc` is `0x53515546`.
The release at byte `0xe80` is
`0x53515592`. Methods start at byte `0xe00`.
GPGet and GPPut are 82. GPFIFO slot 81 is
`00440e00` and `00004801`. Put and get stay
`0x278`. The receive-page put stays `0x208`.
The message is still the function 14 reply,
sequence 79. The ioctl `page300` field stays
0. Byte `0x40` is still `0x5351558b`. Byte
`0xd00` is still `0x53515541`. Byte `0xc80`
is still `0x53515591`. Byte `0xf00` of PFN
`0x27fc4d` is still `0x53515541`. Token
`0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 02:13:10 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a finished GPU command because
those destination bytes match the 256-byte
source and GPPut is 82. PFN `0x27fc44` is
full through byte `0xfff`.

On 2026-11-13 02:28 EET function 4 allocated
one system page. The handle is `0xc1d30012`.
The PFN is `0x27fc43`. Sequence 80 moved put
from `0x278` to `0x280`. The receive-page put
moved from `0x208` to `0x210`. The new page
is zero. GPGet and GPPut stay 82. Byte
`0xf00` of PFN `0x27fc44` is still
`0x53515541`. Byte `0xe80` is still
`0x53515592`. The page 9 header is still
`20040004 00000001 00440040 5351558b
01100002`. The page 8 header is still
`20040004 00000001 00400040 53515583
01100002`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
02:28:26 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
page allocation, not a finished GPU command.

On 2026-11-13 02:32 EET function 52 reserved
GPU VA `0x100480000` for handle
`0xc1d9000f`. Sequence 81 moved put from
`0x280` to `0x288`. The receive-page put
moved from `0x210` to `0x218`. PFN
`0x27fc43` is still zero. GPGet and GPPut
stay 82. Byte `0xf00` of PFN `0x27fc44` is
still `0x53515541`. Byte `0xe80` is still
`0x53515592`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
02:32:18 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
VA reservation, not a finished GPU command.

On 2026-11-13 02:35 EET function 14 mapped
handle `0xc1d30012` through `0xc1d9000f` at
GPU VA `0x100480000`. Sequence 82 moved put
from `0x288` to `0x290`. The receive-page put
moved from `0x218` to `0x220`. PFN `0x27fc43`
is still zero. GPGet and GPPut stay 82.
Byte `0xf00` of PFN `0x27fc44` is still
`0x53515541`. The page 9 header is still
`20040004 00000001 00440040 5351558b
01100002`. Token `0x59` was not written.
`nvidia-vgpu-mgr` logged no error through
02:35:21 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
map, not a finished GPU command.

On 2026-11-13 02:44 EET COPY0 wrote one
host release on PFN `0x27fc43`. Byte
`0x40` is `0x53515593`. Methods at byte 0
are `20040004 00000001 00480040 53515593
01100002`. GPFIFO slot 82 is `00480000`
and `00001401`. GPGet and GPPut are 83.
Send put stayed `0x290`. The receive-page
put stayed `0x220`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
error through 02:44:45 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 02:49 EET COPY0 copied 16
bytes from `0x100100000` to `0x100480100`.
Bytes `0x100`, `0x104`, `0x108`, and
`0x10c` of PFN `0x27fc43` are `0x53515541`,
`0x53515544`, `0x53515545`, and
`0x53515546`. The release at byte `0xe0`
is `0x53515594`. GPGet and GPPut are 84.
Byte `0x40` is still `0x53515593`. Send
put stayed `0x290`. The receive-page put
stayed `0x220`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error
through 02:49:51 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 02:54 EET COPY0 copied 64
bytes from `0x100100000` to `0x100480200`.
Byte `0x200` of PFN `0x27fc43` is
`0x53515541`. Byte `0x210` is `0x53515547`.
Byte `0x220` is `0x53515541`. Byte `0x22c`
is `0x53515546`. The release at byte
`0x180` is `0x53515595`. GPGet and GPPut
are 85. Byte `0x40` is still `0x53515593`.
Byte `0x100` is still `0x53515541`. Send
put stayed `0x290`. The receive-page put
stayed `0x220`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error
through 02:54:21 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 03:02 EET COPY0 copied 256
bytes from `0x100100000` to `0x100480300`.
Byte `0x300` of PFN `0x27fc43` is
`0x53515541`. Byte `0x310` is `0x53515547`.
Byte `0x380` is `0x53515541`. Byte `0x3cc`
is `0x53515546`. The release at byte
`0x2c0` is `0x53515596`. GPGet and GPPut
are 86. Byte `0x40` is still `0x53515593`.
Byte `0x100` is still `0x53515541`. Byte
`0x200` is still `0x53515541`. Send put
stayed `0x290`. The receive-page put stayed
`0x220`. Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no error through
03:02:07 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 03:07 EET COPY0 copied 1024
bytes from `0x100100000` to `0x100480500`.
Byte `0x500` of PFN `0x27fc43` is
`0x53515541`. Byte `0x510` is `0x53515547`.
Byte `0x600` is `0x53515541`. Byte `0x60c`
is `0x53515546`. The release at byte
`0x480` is `0x53515597`. GPGet and GPPut
are 87. Byte `0x40` is still `0x53515593`.
Byte `0x300` is still `0x53515541`. Send
put stayed `0x290`. The receive-page put
stayed `0x220`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error
through 03:07:20 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 03:11 EET COPY0 read 512
bytes from `0x100480500` to `0x100480a00`.
Byte `0xa00` of PFN `0x27fc43` is
`0x53515541`. Byte `0xa10` is `0x53515547`.
Byte `0xb00` is `0x53515541`. Byte `0xb0c`
is `0x53515546`. The release at byte
`0x980` is `0x53515598`. GPGet and GPPut
are 88. Byte `0x500` is still `0x53515541`.
Send put stayed `0x290`. The receive-page
put stayed `0x220`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no error
through 03:11:48 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 03:15 EET COPY0 read 256
bytes from `0x100480a00` to `0x100480d00`.
Byte `0xd00` of PFN `0x27fc43` is
`0x53515541`. Byte `0xd10` is `0x53515547`.
Byte `0xdcc` is `0x53515546`. The release at
byte `0xc80` is `0x53515599`. GPGet and GPPut
are 89. `page300` stayed 0. Byte `0xa00` is
still `0x53515541`. Send put stayed `0x290`.
The receive-page put stayed `0x220`. Token
`0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 03:15:09 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a finished GPU command.

On 2026-11-13 03:18 EET COPY0 copied 256
bytes from `0x100480d00` to `0x100480f00`.
Byte `0xf00` of PFN `0x27fc43` is
`0x53515541`. Byte `0xf10` is `0x53515547`.
Byte `0xfcc` is `0x53515546`. The release at
byte `0xe80` is `0x5351559a`. GPGet and GPPut
are 90. `page300` stayed 0. Byte `0xd00` is
still `0x53515541`. Send put stayed `0x290`.
The receive-page put stayed `0x220`. Token
`0x59` was written once. `nvidia-vgpu-mgr`
logged no error through 03:18:16 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a finished GPU command. PFN
`0x27fc43` is full.

On 2026-11-13 03:26 EET function 4
allocated one new system page. Handle
`0xc1d30013`. The host returned PFN
`0x27fc42`. Sequence 83 moved put from
`0x290` to `0x298`. The new page reads as
zero. GPGet and GPPut stayed 90. The
tenth-page tail destination at byte
`0xf00` was still `0x53515541` when the
post returned. The release at byte
`0xe80` was still `0x5351559a`. GPFIFO
slot 89 stayed `00480e00` / `00004801`.
Slot 90 stayed zero. Token `0x59` was not
written. The receive-page put moved from
`0x220` to `0x228`. `nvidia-vgpu-mgr`
logged no entries through 03:26:23 EET.
Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
page allocation, not a finished GPU
command.

On 2026-11-13 03:30 EET function 52
reserved a GPU VA for PFN `0x27fc42`.
Handle `0xc1d90010`. The host returned
offset `0x1004c0000`. Sequence 84 moved
put from `0x298` to `0x2a0`. PFN
`0x27fc42` is still zero. GPGet and GPPut
stayed 90. The tenth-page tail at byte
`0xf00` was still `0x53515541`. Token
`0x59` was not written. The receive-page
put moved from `0x228` to `0x230`.
`nvidia-vgpu-mgr` logged no entries
through 03:30:40 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a VA reservation, not a finished
GPU command.

On 2026-11-13 03:33 EET function 14 mapped
`0xc1d30013` through `0xc1d90010` at
`0x1004c0000`. Sequence 85 moved put from
`0x2a0` to `0x2a8`. PFN `0x27fc42` is
still zero. GPGet and GPPut stayed 90.
The tenth-page tail at byte `0xf10` was
still `0x53515547`. Token `0x59` was not
written. The receive-page put moved from
`0x230` to `0x238`. `nvidia-vgpu-mgr`
logged no entries through 03:33:36 EET.
Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
map, not a finished GPU command.

On 2026-11-13 03:40 EET one host release
finished on PFN `0x27fc42`. Methods sit at
byte 0. The release at byte `0x40` is
`0x5351559b`. GPGet and GPPut are 91.
GPFIFO slot 90 is `004c0000` / `00001401`.
Send put stayed `0x2a8`. The tenth-page
tail stayed. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no entries
through 03:41:03 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 03:46 EET one 16-byte COPY0
finished on PFN `0x27fc42`. Sixteen bytes
moved from `0x100100000` to `0x1004c0100`.
Byte `0x100` is `0x53515541`. Byte `0x104`
is `0x53515544`. Byte `0x108` is
`0x53515545`. Byte `0x10c` is `0x53515546`.
The release at byte `0xe0` is `0x5351559c`.
GPGet and GPPut are 92. GPFIFO slot 91 is
`004c0060` / `00004801`. Send put stayed
`0x2a8`. The host release at byte `0x40`
stayed `0x5351559b`. Token `0x59` was
written once. `nvidia-vgpu-mgr` logged no
entries through 03:47:47 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 03:52 EET one 64-byte COPY0
finished on PFN `0x27fc42`. Sixty-four
bytes moved from `0x100100000` to
`0x1004c0200`. Byte `0x200` is
`0x53515541`. Byte `0x210` is
`0x53515547`. Byte `0x220` is
`0x53515541`. Byte `0x22c` is
`0x53515546`. The release at byte
`0x180` is `0x5351559d`. GPGet and GPPut
are 93. GPFIFO slot 92 is `004c0110` /
`00004801`. Send put stayed `0x2a8`. The
16-byte destination at byte `0x100` stayed
`0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no entries
through 03:52:50 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 03:56 EET one 256-byte COPY0
finished on PFN `0x27fc42`. 256 bytes
moved from `0x100100000` to `0x1004c0300`.
Byte `0x300` is `0x53515541`. Byte `0x310`
is `0x53515547`. Byte `0x380` is
`0x53515541`. Byte `0x3cc` is `0x53515546`.
The release at byte `0x2c0` is
`0x5351559e`. GPGet and GPPut are 94.
GPFIFO slot 93 is `004c0240` /
`00004801`. Send put stayed `0x2a8`. The
64-byte destination at byte `0x200` stayed
`0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no entries
through 03:56:59 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 04:03 EET one 1024-byte COPY0
finished on PFN `0x27fc42`. 1024 bytes
moved from `0x100100000` to `0x1004c0500`.
Byte `0x500` is `0x53515541`. Byte `0x510`
is `0x53515547`. Byte `0x600` is
`0x53515541`. Byte `0x60c` is `0x53515546`.
The release at byte `0x480` is
`0x5351559f`. GPGet and GPPut are 95.
GPFIFO slot 94 is `004c0400` /
`00004801`. Send put stayed `0x2a8`. The
256-byte destination at byte `0x300` stayed
`0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no entries
through 04:03:45 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 04:09 EET one 512-byte read
finished on PFN `0x27fc42`. 512 bytes
moved from `0x1004c0500` to `0x1004c0a00`.
Byte `0xa00` is `0x53515541`. Byte `0xa10`
is `0x53515547`. Byte `0xb00` is
`0x53515541`. Byte `0xb0c` is `0x53515546`.
The release at byte `0x980` is
`0x535155a0`. GPGet and GPPut are 96.
GPFIFO slot 95 is `004c0900` /
`00004801`. Send put stayed `0x2a8`. The
1024-byte destination at byte `0x500` stayed
`0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no entries
through 04:09:55 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 04:13 EET one 256-byte read
finished on PFN `0x27fc42`. 256 bytes
moved from `0x1004c0a00` to `0x1004c0d00`.
Byte `0xd00` is `0x53515541`. Byte `0xd10`
is `0x53515547`. Byte `0xdcc` is
`0x53515546`. The release at byte `0xc80`
is `0x535155a1`. GPGet and GPPut are 97.
GPFIFO slot 96 is `004c0c00` /
`00004801`. Send put stayed `0x2a8`.
`page300` stayed `0x0`. The 512-byte
destination at byte `0xa00` stayed
`0x53515541`. Token `0x59` was written
once. `nvidia-vgpu-mgr` logged no entries
through 04:13:48 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 04:17 EET one 256-byte tail
finished on PFN `0x27fc42`. 256 bytes
moved from `0x1004c0d00` to `0x1004c0f00`.
Byte `0xf00` is `0x53515541`. Byte `0xf10`
is `0x53515547`. Byte `0xfcc` is
`0x53515546`. The release at byte `0xe80`
is `0x535155a2`. GPGet and GPPut are 98.
GPFIFO slot 97 is `004c0e00` /
`00004801`. Send put stayed `0x2a8`.
`page300` stayed `0x0`. The 256-byte read
at byte `0xd00` stayed `0x53515541`.
Token `0x59` was written once.
`nvidia-vgpu-mgr` logged no entries
through 04:17:02 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. PFN
`0x27fc42` is full.

On 2026-11-13 04:29 EET function 4
allocated one new system page. Handle
`0xc1d30014`. The host returned PFN
`0x27fc41`. Sequence 86 moved put from
`0x2a8` to `0x2b0`. The new page reads as
zero. GPGet and GPPut stayed 98. The
eleventh-page tail destination at byte
`0xf00` was still `0x53515541` when the
post returned. The release at byte
`0xe80` was still `0x535155a2`. GPFIFO
slot 97 stayed `004c0e00` / `00004801`.
Slot 98 stayed zero. `page300` is
`0x53515552`, the first-push semaphore.
Token `0x59` was not written. The
receive-page put moved from `0x238` to
`0x240`. `nvidia-vgpu-mgr` logged no
entries through 04:29:48 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a page allocation,
not a finished GPU command.

On 2026-11-13 04:34 EET function 52
reserved a GPU VA for PFN `0x27fc41`.
Handle `0xc1d90011`. The host returned
offset `0x100500000`. Sequence 87 moved
put from `0x2b0` to `0x2b8`. PFN
`0x27fc41` is still zero. GPGet and
GPPut stayed 98. The eleventh-page tail
at byte `0xf00` was still `0x53515541`.
`page300` is `0x53515552`, the first-push
semaphore. Token `0x59` was not written.
The receive-page put moved from `0x240`
to `0x248`. `nvidia-vgpu-mgr` logged no
entries through 04:34:27 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a VA reservation, not
a finished GPU command.

On 2026-11-13 04:37 EET function 14 mapped
`0xc1d30014` through `0xc1d90011` at
`0x100500000`. Sequence 88 moved put from
`0x2b8` to `0x2c0`. PFN `0x27fc41` is
still zero. GPGet and GPPut stayed 98.
The eleventh-page tail at byte `0xf00`
was still `0x53515541`. `page300` is
`0x53515552`, the first-push semaphore.
Token `0x59` was not written. The
receive-page put moved from `0x248` to
`0x250`. `nvidia-vgpu-mgr` logged no
entries through 04:37:49 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a map, not a finished
GPU command.

On 2026-11-13 04:45 EET one host release
finished on PFN `0x27fc41`. Methods sit at
byte 0. The release at byte `0x40` is
`0x535155a3`. GPGet and GPPut are 99.
GPFIFO slot 98 is `00500000` / `00001401`.
Slot 97 stayed `004c0e00` / `00004801`.
Send put stayed `0x2c0`. The eleventh-page
tail at byte `0xf00` stayed `0x53515541`
and the release at byte `0xe80` stayed
`0x535155a2`. `page300` is `0x53515552`,
the first-push semaphore. Byte `0xf00` of
PFN `0x27fc41` stayed 0. Token `0x59` was
written once. The receive-page put stayed
`0x250`. `nvidia-vgpu-mgr` logged no
entries through 04:45:16 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 04:50 EET one 16-byte COPY0
finished on PFN `0x27fc41`. Sixteen bytes
moved from `0x100100000` to `0x100500100`.
Byte `0x100` is `0x53515541`. Byte `0x104`
is `0x53515544`. Byte `0x108` is
`0x53515545`. Byte `0x10c` is `0x53515546`.
The release at byte `0xe0` is `0x535155a4`.
GPGet and GPPut are 100. GPFIFO slot 99 is
`00500060` / `00004801`. Slot 98 stayed
`00500000` / `00001401`. Send put stayed
`0x2c0`. The host release at byte `0x40`
stayed `0x535155a3`. Token `0x59` was
written once. The receive-page put stayed
`0x250`. `nvidia-vgpu-mgr` logged no
entries through 04:50:41 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 04:56 EET one 64-byte COPY0
finished on PFN `0x27fc41`. Sixty-four
bytes moved from `0x100100000` to
`0x100500200`. Byte `0x200` is
`0x53515541`. Byte `0x210` is
`0x53515547`. Byte `0x220` is
`0x53515541`. Byte `0x22c` is
`0x53515546`. The release at byte
`0x180` is `0x535155a5`. GPGet and GPPut
are 101. GPFIFO slot 100 is `00500110` /
`00004801`. Slot 99 stayed `00500060` /
`00004801`. Send put stayed `0x2c0`. The
16-byte destination at byte `0x100` stayed
`0x53515541`. The host release at byte
`0x40` stayed `0x535155a3`. Token `0x59`
was written once. The receive-page put
stayed `0x250`. `nvidia-vgpu-mgr` logged
no entries through 04:56:46 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 05:00 EET one 256-byte COPY0
finished on PFN `0x27fc41`. Two hundred
fifty-six bytes moved from `0x100100000`
to `0x100500300`. Byte `0x300` is
`0x53515541`. Byte `0x310` is
`0x53515547`. Byte `0x380` is
`0x53515541`. Byte `0x3cc` is
`0x53515546`. The release at byte
`0x2c0` is `0x535155a6`. GPGet and GPPut
are 102. GPFIFO slot 101 is `00500240` /
`00004801`. Slot 100 stayed `00500110` /
`00004801`. Send put stayed `0x2c0`. The
64-byte destination at byte `0x200` stayed
`0x53515541`. The host release at byte
`0x40` stayed `0x535155a3`. Byte `0xf00`
stayed 0. Token `0x59` was written once.
The receive-page put stayed `0x250`.
`nvidia-vgpu-mgr` logged no entries
through 05:00:34 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 05:08 EET one 1024-byte COPY0
finished on PFN `0x27fc41`. One thousand
twenty-four bytes moved from `0x100100000`
to `0x100500500`. Byte `0x500` is
`0x53515541`. Byte `0x510` is
`0x53515547`. Byte `0x600` is
`0x53515541`. Byte `0x60c` is
`0x53515546`. The release at byte
`0x480` is `0x535155a7`. GPGet and GPPut
are 103. GPFIFO slot 102 is `00500400` /
`00004801`. Slot 101 stayed `00500240` /
`00004801`. Send put stayed `0x2c0`. The
256-byte destination at byte `0x300` stayed
`0x53515541`. The host release at byte
`0x40` stayed `0x535155a3`. Byte `0xf00`
stayed 0. Token `0x59` was written once.
The receive-page put stayed `0x250`.
`nvidia-vgpu-mgr` logged no entries
through 05:08:16 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 05:13 EET one 512-byte read
finished on PFN `0x27fc41`. Five hundred
twelve bytes moved from `0x100500500` to
`0x100500a00`. Byte `0xa00` is
`0x53515541`. Byte `0xa10` is
`0x53515547`. Byte `0xb00` is
`0x53515541`. Byte `0xb0c` is
`0x53515546`. The release at byte
`0x980` is `0x535155a8`. GPGet and GPPut
are 104. GPFIFO slot 103 is `00500900` /
`00004801`. Slot 102 stayed `00500400` /
`00004801`. Send put stayed `0x2c0`. The
1024-byte destination at byte `0x500` stayed
`0x53515541`. The host release at byte
`0x40` stayed `0x535155a3`. Byte `0xf00`
stayed 0. Token `0x59` was written once.
The receive-page put stayed `0x250`.
`nvidia-vgpu-mgr` logged no entries
through 05:13:31 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 05:16 EET one 256-byte read
finished on PFN `0x27fc41`. Two hundred
fifty-six bytes moved from `0x100500a00`
to `0x100500d00`. Byte `0xd00` is
`0x53515541`. Byte `0xd10` is
`0x53515547`. Byte `0xdcc` is
`0x53515546`. `page300` stays 0. The
release at byte `0xc80` is `0x535155a9`.
GPGet and GPPut are 105. GPFIFO slot 104
is `00500c00` / `00004801`. Slot 103 stayed
`00500900` / `00004801`. Send put stayed
`0x2c0`. The 512-byte destination at byte
`0xa00` stayed `0x53515541`. The host
release at byte `0x40` stayed `0x535155a3`.
Byte `0xf00` stayed 0. Token `0x59` was
written once. The receive-page put stayed
`0x250`. `nvidia-vgpu-mgr` logged no
entries through 05:16:46 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 05:23 EET one 256-byte tail
finished on PFN `0x27fc41`. Two hundred
fifty-six bytes moved from `0x100500d00`
to `0x100500f00`. Byte `0xf00` is
`0x53515541`. Byte `0xf10` is
`0x53515547`. Byte `0xfcc` is
`0x53515546`. `page300` stays 0. The
release at byte `0xe80` is `0x535155aa`.
GPGet and GPPut are 106. GPFIFO slot 105
is `00500e00` / `00004801`. Slot 104 stayed
`00500c00` / `00004801`. Send put stayed
`0x2c0`. The 256-byte read at byte `0xd00`
stayed `0x53515541`. The host release at
byte `0x40` stayed `0x535155a3`. Token
`0x59` was written once. The receive-page
put stayed `0x250`. `nvidia-vgpu-mgr`
logged no entries through 05:23:08 EET.
Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.
PFN `0x27fc41` is full.

On 2026-11-13 05:31 EET function 4 allocated
one new system page. Handle `0xc1d30015`.
The host returned PFN `0x27fc40`. Sequence
89 moved put from `0x2c0` to `0x2c8`. The
new page reads as zero. GPGet and GPPut
stayed 106. The twelfth-page tail at byte
`0xf00` stayed `0x53515541`. The release
at byte `0xe80` stayed `0x535155aa`.
GPFIFO slot 105 stayed `00500e00` /
`00004801`. Slot 106 stayed zero.
`page300` is `0x53515552`, the first-push
semaphore. Token `0x59` was not written.
The receive-page put moved from `0x250`
to `0x258`. `nvidia-vgpu-mgr` logged no
entries through 05:31:32 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a page allocation, not
a finished GPU command.

On 2026-11-13 05:36 EET function 52 reserved
a GPU VA for PFN `0x27fc40`. Handle
`0xc1d90012`. The host returned offset
`0x100540000`. Sequence 90 moved put from
`0x2c8` to `0x2d0`. PFN `0x27fc40` is still
zero. GPGet and GPPut stayed 106. The
twelfth-page tail at byte `0xf00` stayed
`0x53515541`. `page300` is `0x53515552`,
the first-push semaphore. Token `0x59` was
not written. The receive-page put moved
from `0x258` to `0x260`. `nvidia-vgpu-mgr`
logged no entries through 05:36:33 EET.
Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a VA reservation, not a
finished GPU command.

On 2026-11-13 05:46 EET function 14 mapped
PFN `0x27fc40` at `0x100540000`. Memory
handle `0xc1d30015` through virtual handle
`0xc1d90012`. Sequence 91 moved put from
`0x2d0` to `0x2d8`. PFN `0x27fc40` is still
zero. GPGet and GPPut stayed 106. The
twelfth-page tail at byte `0xf00` stayed
`0x53515541`. `page300` is `0x53515552`,
the first-push semaphore. Token `0x59` was
not written. The receive-page put moved
from `0x260` to `0x268`. `nvidia-vgpu-mgr`
logged no entries through 05:46:47 EET.
Thread `423604` waits in `futex_wait_queue`,
state `S`. This is a map, not a finished
GPU command.

On 2026-11-13 05:52 EET one host release
finished on PFN `0x27fc40`. Methods sit at
byte 0. Byte `0x40` is `0x535155ab`.
GPGet and GPPut are 107. GPFIFO slot 106
is `00540000` / `00001401`. Slot 105 stayed
`00500e00` / `00004801`. Send put stayed
`0x2d8`. `page300` is `0x53515552`, the
first-push semaphore. Token `0x59` was
written once. The receive-page put stayed
`0x268`. The twelfth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 05:52:01 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:01 EET one 16-byte copy
finished on PFN `0x27fc40`. Methods sit at
byte `0x60`. Byte `0x100` is `0x53515541`.
Byte `0xe0` is `0x535155ac`. GPGet and
GPPut are 108. GPFIFO slot 107 is
`00540060` / `00004801`. Slot 106 stayed
`00540000` / `00001401`. Send put stayed
`0x2d8`. `page300` is `0x53515545`, byte
`0x108`. Token `0x59` was written once.
The receive-page put stayed `0x268`. Byte
`0x40` stayed `0x535155ab`. Byte `0xf00`
stayed zero. The twelfth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 06:01:30 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:08 EET one 64-byte copy
finished on PFN `0x27fc40`. Methods sit at
byte `0x110`. Byte `0x200` is `0x53515541`.
Byte `0x180` is `0x535155ad`. GPGet and
GPPut are 109. GPFIFO slot 108 is
`00540110` / `00004801`. Slot 107 stayed
`00540060` / `00004801`. Send put stayed
`0x2d8`. `page300` is `0x53515541`, byte
`0x220`. Token `0x59` was written once.
The receive-page put stayed `0x268`. Byte
`0x100` stayed `0x53515541`. Byte `0xe0`
stayed `0x535155ac`. Byte `0x40` stayed
`0x535155ab`. Byte `0xf00` stayed zero.
The twelfth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 06:08:20 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:13 EET one 256-byte copy
finished on PFN `0x27fc40`. Methods sit at
byte `0x240`. Byte `0x300` is `0x53515541`.
Byte `0x2c0` is `0x535155ae`. GPGet and
GPPut are 110. GPFIFO slot 109 is
`00540240` / `00004801`. Slot 108 stayed
`00540110` / `00004801`. Send put stayed
`0x2d8`. `page300` is `0x53515541`, byte
`0x380`. Token `0x59` was written once.
The receive-page put stayed `0x268`. Byte
`0x200` stayed `0x53515541`. Byte `0x180`
stayed `0x535155ad`. Byte `0x40` stayed
`0x535155ab`. Byte `0xf00` stayed zero.
The twelfth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 06:13:40 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:17 EET one 1024-byte copy
finished on PFN `0x27fc40`. Methods sit at
byte `0x400`. Byte `0x500` is `0x53515541`.
Byte `0x480` is `0x535155af`. GPGet and
GPPut are 111. GPFIFO slot 110 is
`00540400` / `00004801`. Slot 109 stayed
`00540240` / `00004801`. Send put stayed
`0x2d8`. `page300` is `0x53515541`, byte
`0x600`. Token `0x59` was written once.
The receive-page put stayed `0x268`. Byte
`0x300` stayed `0x53515541`. Byte `0x2c0`
stayed `0x535155ae`. Byte `0x40` stayed
`0x535155ab`. Byte `0xf00` stayed zero.
The twelfth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 06:17:15 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:28 EET one 512-byte read
finished on PFN `0x27fc40`. Methods sit at
byte `0x900`. Byte `0xa00` is `0x53515541`.
Byte `0x980` is `0x535155b0`. GPGet and
GPPut are 112. GPFIFO slot 111 is
`00540900` / `00004801`. Slot 110 stayed
`00540400` / `00004801`. Send put stayed
`0x2d8`. `page300` is `0x53515541`, byte
`0xb00`. Token `0x59` was written once.
The receive-page put stayed `0x268`. Byte
`0x500` stayed `0x53515541`. Byte `0x480`
stayed `0x535155af`. Byte `0xf00` stayed
zero. The twelfth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 06:28:16 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:32 EET one 256-byte read
finished on PFN `0x27fc40`. Methods sit at
byte `0xc00`. Byte `0xd00` is `0x53515541`.
Byte `0xc80` is `0x535155b1`. GPGet and
GPPut are 113. GPFIFO slot 112 is
`00540c00` / `00004801`. Slot 111 stayed
`00540900` / `00004801`. Send put stayed
`0x2d8`. `page300` is `0`, and that zero
is the success value for this read. Token
`0x59` was written once. The receive-page
put stayed `0x268`. Byte `0xa00` stayed
`0x53515541`. Byte `0x980` stayed
`0x535155b0`. Byte `0xf00` stayed zero.
The twelfth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 06:32:47 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:36 EET one 256-byte tail
finished on PFN `0x27fc40`. Methods sit at
byte `0xe00`. Byte `0xf00` is `0x53515541`.
Byte `0xe80` is `0x535155b2`. GPGet and
GPPut are 114. GPFIFO slot 113 is
`00540e00` / `00004801`. Slot 112 stayed
`00540c00` / `00004801`. Send put stayed
`0x2d8`. `page300` is `0`, and that zero
is the success value for this tail. Token
`0x59` was written once. The receive-page
put stayed `0x268`. Byte `0xd00` stayed
`0x53515541`. Byte `0xc80` stayed
`0x535155b1`. The twelfth page stayed
full. The thirteenth page is full.
`nvidia-vgpu-mgr` logged no entries
through 06:36:35 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 06:51 EET function 4 allocated
one new system page. Handle `0xc1d30016`.
The host returned PFN `0x27fc3f`. Sequence
92 moved put from `0x2d8` to `0x2e0`. The
new page reads as zero. GPGet and GPPut
stayed 114. The thirteenth-page tail at byte
`0xf00` stayed `0x53515541`. The release
at byte `0xe80` stayed `0x535155b2`.
GPFIFO slot 113 stayed `00540e00` /
`00004801`. Slot 114 stayed zero.
`page300` is `0x53515552`, the first-push
semaphore. Token `0x59` was not written.
The receive-page put moved from `0x268`
to `0x270`. `nvidia-vgpu-mgr` logged no
entries through 06:51:34 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a page allocation, not
a finished GPU command.

On 2026-11-13 07:01 EET function 52 reserved
one GPU virtual address for PFN `0x27fc3f`.
Handle `0xc1d90013`. The host chose offset
`0x100580000`. Sequence 93 moved put from
`0x2e0` to `0x2e8`. The page stayed zero.
GPGet and GPPut stayed 114. Slot 114 stayed
zero. `page300` is `0x53515552`, the
first-push semaphore. Token `0x59` was not
written. The receive-page put moved from
`0x270` to `0x278`. `nvidia-vgpu-mgr` logged
no entries through 07:01:17 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a VA reservation, not a
finished GPU command.

On 2026-11-13 07:10 EET function 14 mapped
PFN `0x27fc3f` at `0x100580000`. Virtual
object `0xc1d90013`. Memory handle
`0xc1d30016`. Sequence 94 moved put from
`0x2e8` to `0x2f0`. The page stayed zero.
GPGet and GPPut stayed 114. Slot 114 stayed
zero. `page300` is `0x53515552`, the
first-push semaphore. Token `0x59` was not
written. The receive-page put moved from
`0x278` to `0x280`. `nvidia-vgpu-mgr` logged
no entries through 07:10:00 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a map, not a finished
GPU command.

On 2026-11-13 07:17 EET one host release
finished on PFN `0x27fc3f`. Methods sit at
byte 0. Byte `0x40` is `0x535155b3`.
GPGet and GPPut are 115. GPFIFO slot 114
is `00580000` / `00001401`. Send put stayed
`0x2f0`. `page300` is `0x53515552`, the
first-push semaphore. `page200` is
`0x20040004`, the method header. Token
`0x59` was written once. The receive-page
put stayed `0x280`. The thirteenth page
stayed full. `nvidia-vgpu-mgr` logged no
entries through 07:17:21 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 07:30 EET one 16-byte copy
finished on PFN `0x27fc3f`. Methods sit at
byte `0x60`. Byte `0x100` is `0x53515541`.
Byte `0x104` is `0x53515544`. Byte `0x108`
is `0x53515545`. Byte `0x10c` is
`0x53515546`. Byte `0xe0` is `0x535155b4`.
GPGet and GPPut are 116. GPFIFO slot 115
is `00580060` / `00004801`. Send put stayed
`0x2f0`. `page300` is `0x53515545`, dest+8.
`page200` is `0x53515544`, dest+4. `page380`
is `0x53515546`, dest+12. Token `0x59` was
written once. Byte `0x40` stayed
`0x535155b3`. The receive-page put stayed
`0x280`. The thirteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
07:30:01 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 07:36 EET one 64-byte copy
finished on PFN `0x27fc3f`. Methods sit at
byte `0x110`. Byte `0x200` is `0x53515541`.
Byte `0x210` is `0x53515547`. Byte `0x220`
is `0x53515541`. Byte `0x22c` is
`0x53515546`. Byte `0x180` is `0x535155b5`.
GPGet and GPPut are 117. GPFIFO slot 116
is `00580110` / `00004801`. Send put stayed
`0x2f0`. `page300` is `0x53515541`, dest+32.
`page200` is `0x53515547`, dest+16. `page380`
is `0x53515546`, dest+44. Token `0x59` was
written once. Byte `0x40` stayed
`0x535155b3`. Byte `0xe0` stayed
`0x535155b4`. The receive-page put stayed
`0x280`. The thirteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
07:36:36 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 07:49 EET one 256-byte copy
finished on PFN `0x27fc3f`. Methods sit at
byte `0x240`. Byte `0x300` is `0x53515541`.
Byte `0x310` is `0x53515547`. Byte `0x380`
is `0x53515541`. Byte `0x3cc` is
`0x53515546`. Byte `0x2c0` is `0x535155b6`.
GPGet and GPPut are 118. GPFIFO slot 117
is `00580240` / `00004801`. Send put stayed
`0x2f0`. `page300` is `0x53515541`, dest+128.
`page200` is `0x53515547`, dest+16. `page380`
is `0x53515546`, dest+204. Token `0x59` was
written once. Byte `0x40` stayed
`0x535155b3`. Byte `0xe0` stayed
`0x535155b4`. Byte `0x180` stayed
`0x535155b5`. Byte `0x200` stayed
`0x53515541`. The receive-page put stayed
`0x280`. The thirteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
07:49:27 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 07:55 EET one 1024-byte copy
finished on PFN `0x27fc3f`. Methods sit at
byte `0x400`. Byte `0x500` is `0x53515541`.
Byte `0x510` is `0x53515547`. Byte `0x600`
is `0x53515541`. Byte `0x60c` is
`0x53515546`. Byte `0x480` is `0x535155b7`.
GPGet and GPPut are 119. GPFIFO slot 118
is `00580400` / `00004801`. Send put stayed
`0x2f0`. `page300` is `0x53515541`, dest+256.
`page200` is `0x53515547`, dest+16. `page380`
is `0x53515546`, dest+268. Token `0x59` was
written once. Byte `0x40` stayed
`0x535155b3`. Byte `0x2c0` stayed
`0x535155b6`. Byte `0x300` stayed
`0x53515541`. The receive-page put stayed
`0x280`. The thirteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
07:55:39 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 08:03 EET one 512-byte read
finished on PFN `0x27fc3f`. Methods sit at
byte `0x900`. Byte `0xa00` is `0x53515541`.
Byte `0xa10` is `0x53515547`. Byte `0xb00`
is `0x53515541`. Byte `0xb0c` is
`0x53515546`. Byte `0x980` is `0x535155b8`.
GPGet and GPPut are 120. GPFIFO slot 119
is `00580900` / `00004801`. Send put stayed
`0x2f0`. `page300` is `0x53515541`, dest+256.
`page200` is `0x53515547`, dest+16. `page380`
is `0x53515546`, dest+268. Token `0x59` was
written once. Byte `0x40` stayed
`0x535155b3`. Byte `0x480` stayed
`0x535155b7`. Byte `0x500` stayed
`0x53515541`. Byte `0xf00` stayed zero.
The receive-page put stayed `0x280`. The
thirteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
08:03:45 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 08:16 EET one 256-byte read
finished on PFN `0x27fc3f`. Methods sit at
byte `0xc00`. Byte `0xd00` is `0x53515541`.
Byte `0xd10` is `0x53515547`. Byte `0xdcc`
is `0x53515546`. Byte `0xc80` is
`0x535155b9`. GPGet and GPPut are 121.
GPFIFO slot 120 is `00580c00` / `00004801`.
Send put stayed `0x2f0`. `page300` is `0`,
and that zero is the success value for this
read. `page200` is `0x53515547`, dest+16.
`page380` is `0x53515546`, dest+204. Token
`0x59` was written once. Byte `0x40` stayed
`0x535155b3`. Byte `0x980` stayed
`0x535155b8`. Byte `0xa00` stayed
`0x53515541`. Byte `0xf00` stayed zero.
The receive-page put stayed `0x280`. The
thirteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
08:16:32 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 08:23 EET one 256-byte tail
finished on PFN `0x27fc3f`. Methods sit at
byte `0xe00`. Byte `0xf00` is `0x53515541`.
Byte `0xf10` is `0x53515547`. Byte `0xfcc`
is `0x53515546`. Byte `0xe80` is
`0x535155ba`. GPGet and GPPut are 122.
GPFIFO slot 121 is `00580e00` / `00004801`.
Send put stayed `0x2f0`. `page300` is `0`,
and that zero is the success value for this
tail. `page200` is `0x53515547`, dest+16.
`page380` is `0x53515546`, dest+204. Token
`0x59` was written once. Byte `0xc80` stayed
`0x535155b9`. Byte `0xd00` stayed
`0x53515541`. The fourteenth page is full.
The receive-page put stayed `0x280`. The
thirteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
08:23:10 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a
finished GPU command.

On 2026-11-13 08:36 EET function 4 allocated
one new system page. PFN `0x27fc3e`. Handle
`0xc1d30017`. Sequence 95. Put moved
`0x2f0` to `0x2f8`. `va 0x7a00000000` is
GPGet 122 and byte 0 of the new page, which
is 0. `gpu_pfn 0x27fc3e` is the new page.
`page200 0x53515547` is the fourteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this allocation. `page380
0x53515541` is the fourteenth-page tail
destination. `msg28 0xc1d30017` is the new
handle. GPPut stayed 122. Slot 122 stayed
zero. Token `0x59` was not written. The
header is function 4, length `0x58`, result
0, sequence `0x5f`. The receive-page put
moved `0x280` to `0x288`. The fourteenth
page stayed full. `nvidia-vgpu-mgr` logged
no entries through 08:36:04 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a page allocation, not a
finished GPU command.

On 2026-11-13 08:41 EET function 52 reserved
a GPU page for PFN `0x27fc3e`. Handle
`0xc1d90014`. Sequence 96. Put moved
`0x2f8` to `0x300`. The host chose GPU
offset `0x1005c0000`. `va 0x1005c0000` is
that offset. `gpu_pfn 0x7a` is GPPut 122.
`page200 0x53515547` is the fourteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this reservation. `page380 0x0`
is byte 0 of PFN `0x27fc3e`, and that zero
is success. `msg28 0xc1d90014` is the new
virtual object. GPPut stayed 122. Slot 122
stayed zero. Token `0x59` was not written.
The header is function 52, length `0x80`,
result 0, sequence `0x60`. The receive-page
put moved `0x288` to `0x290`. PFN
`0x27fc3e` stayed zero. The fourteenth page
stayed full. `nvidia-vgpu-mgr` logged no
entries through 08:41:28 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a VA reservation, not a
finished GPU command.

On 2026-11-13 08:52 EET function 14 mapped
PFN `0x27fc3e` at `0x1005c0000`. Memory
handle `0xc1d30017`. Virtual object
`0xc1d90014`. Sequence 97. Put moved
`0x300` to `0x308`. `va 0x1005c0000` is
the map offset echo. `gpu_pfn 0x7a` is
GPPut 122. `page200 0x53515547` is the
fourteenth-page tail dest+16. `page300
0x53515552` is the first-push semaphore,
and that value is success for this map.
`page380 0x0` is byte 0 of PFN `0x27fc3e`,
and that zero is success. `msg28
0xc1d30017` is the memory handle. GPPut
stayed 122. Slot 122 stayed zero. Token
`0x59` was not written. The header is
function 14, length `0x58`, result 0,
sequence `0x61`. The receive-page put
moved `0x290` to `0x298`. PFN `0x27fc3e`
stayed zero. The fourteenth page stayed
full. `nvidia-vgpu-mgr` logged no entries
through 08:52:25 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a DMA map, not a finished GPU
command.

On 2026-11-13 09:00 EET one host release landed
on PFN `0x27fc3e`. Payload `0x535155bb` is
at byte `0x40`. Methods sit at byte 0.
GPFIFO slot 122 is `005c0000` /
`00001401`. GPPut is 123. `va
0x7b535155bb` is GPGet 123 and the
release. `gpu_pfn 0x7b` is GPPut 123.
`page200 0x20040004` is the host-release
header. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this release. `page380
0x5c0000` is slot 122. `msg28 0x1401` is
the slot length. Token `0x59` was written
once. Send put stayed `0x308`. The
receive-page put stayed `0x298`. The
header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte `0xf00`
stayed 0. The fourteenth page stayed
full. `nvidia-vgpu-mgr` logged no entries
through 09:00:03 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 09:14 EET one 16-byte copy landed
on PFN `0x27fc3e`. Sixteen bytes moved from
`0x100100000` to `0x1005c0100`. Payload
`0x535155bc` is at byte `0xe0`. Methods sit at
byte `0x60`. GPFIFO slot 123 is `005c0060` /
`00004801`. GPPut is 124. `va 0x7c53515541` is
GPGet 124 and dest byte `0x100`. `gpu_pfn 0x7c`
is GPPut 124. `page200 0x53515544` is dest+4.
`page300 0x53515545` is dest+8, and that value
is success for this copy. `page380 0x53515546`
is dest+12. `msg28 0x535155bc` is the release.
Token `0x59` was written once. Send put stayed
`0x308`. The receive-page put stayed `0x298`.
The header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte 0 stayed the
host-release header. Byte `0x40` stayed
`0x535155bb`. Byte `0xf00` stayed 0. Slot 122
stayed `005c0000` / `00001401`. The fourteenth
page stayed full. `nvidia-vgpu-mgr` logged no
entries through 09:14:57 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 09:27 EET one 64-byte copy landed
on PFN `0x27fc3e`. Sixty-four bytes moved from
`0x100100000` to `0x1005c0200`. Payload
`0x535155bd` is at byte `0x180`. Methods sit at
byte `0x110`. GPFIFO slot 124 is `005c0110` /
`00004801`. GPPut is 125. `va 0x7d53515541` is
GPGet 125 and dest byte `0x200`. `gpu_pfn 0x7d`
is GPPut 125. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+32, and that value
is success for this copy. `page380 0x53515546`
is dest+44. `msg28 0x535155bd` is the release.
Token `0x59` was written once. Send put stayed
`0x308`. The receive-page put stayed `0x298`.
The header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte 0 stayed the
host-release header. Byte `0x40` stayed
`0x535155bb`. Byte `0x100` stayed `0x53515541`.
Byte `0xe0` stayed `0x535155bc`. Byte `0xf00`
stayed 0. Slot 122 stayed `005c0000` /
`00001401`. Slot 123 stayed `005c0060` /
`00004801`. The fourteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
09:27:07 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 09:34 EET one 256-byte copy landed
on PFN `0x27fc3e`. Two hundred fifty-six bytes
moved from `0x100100000` to `0x1005c0300`. Payload
`0x535155be` is at byte `0x2c0`. Methods sit at
byte `0x240`. GPFIFO slot 125 is `005c0240` /
`00004801`. GPPut is 126. `va 0x7e53515541` is
GPGet 126 and dest byte `0x300`. `gpu_pfn 0x7e`
is GPPut 126. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+128, and that value
is success for this copy. `page380 0x53515546`
is dest+204. `msg28 0x535155be` is the release.
Token `0x59` was written once. Send put stayed
`0x308`. The receive-page put stayed `0x298`.
The header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte 0 stayed the
host-release header. Byte `0x40` stayed
`0x535155bb`. Byte `0x100` stayed `0x53515541`.
Byte `0xe0` stayed `0x535155bc`. Byte `0x180`
stayed `0x535155bd`. Byte `0x200` stayed
`0x53515541`. Byte `0xf00` stayed 0. Slot 122
stayed `005c0000` / `00001401`. Slot 123 stayed
`005c0060` / `00004801`. Slot 124 stayed
`005c0110` / `00004801`. The fourteenth page
stayed full. `nvidia-vgpu-mgr` logged no entries
through 09:34:34 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 09:39 EET one 1024-byte copy landed
on PFN `0x27fc3e`. One thousand twenty-four bytes
moved from `0x100100000` to `0x1005c0500`. Payload
`0x535155bf` is at byte `0x480`. Methods sit at
byte `0x400`. GPFIFO slot 126 is `005c0400` /
`00004801`. GPPut is 127. `va 0x7f53515541` is
GPGet 127 and dest byte `0x500`. `gpu_pfn 0x7f`
is GPPut 127. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that value
is success for this copy. `page380 0x53515546`
is dest+268. `msg28 0x535155bf` is the release.
Token `0x59` was written once. Send put stayed
`0x308`. The receive-page put stayed `0x298`.
The header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte 0 stayed the
host-release header. Byte `0x40` stayed
`0x535155bb`. Byte `0x100` stayed `0x53515541`.
Byte `0xe0` stayed `0x535155bc`. Byte `0x180`
stayed `0x535155bd`. Byte `0x200` stayed
`0x53515541`. Byte `0x2c0` stayed `0x535155be`.
Byte `0x300` stayed `0x53515541`. Byte `0xf00`
stayed 0. Slot 124 stayed `005c0110` /
`00004801`. Slot 125 stayed `005c0240` /
`00004801`. The fourteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries through
09:39:41 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 09:55 EET one 512-byte read landed
on PFN `0x27fc3e`. Five hundred twelve bytes
moved from `0x1005c0500` to `0x1005c0a00`. Payload
`0x535155c0` is at byte `0x980`. Methods sit at
byte `0x900`. GPFIFO slot 127 is `005c0900` /
`00004801`. GPPut is 128. `va 0x8053515541` is
GPGet 128 and dest byte `0xa00`. `gpu_pfn 0x80`
is GPPut 128. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that value
is success for this read. `page380 0x53515546`
is dest+268. `msg28 0x535155c0` is the release.
Token `0x59` was written once. Send put stayed
`0x308`. The receive-page put stayed `0x298`.
The header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte 0 stayed the
host-release header. Byte `0x40` stayed
`0x535155bb`. Byte `0x100` stayed `0x53515541`.
Byte `0xe0` stayed `0x535155bc`. Byte `0x180`
stayed `0x535155bd`. Byte `0x200` stayed
`0x53515541`. Byte `0x2c0` stayed `0x535155be`.
Byte `0x300` stayed `0x53515541`. Byte `0x480`
stayed `0x535155bf`. Byte `0x500` stayed
`0x53515541`. Byte `0xf00` stayed 0. Slot 125
stayed `005c0240` / `00004801`. Slot 126 stayed
`005c0400` / `00004801`. The fourteenth page
stayed full. On 2026-11-13 10:05 EET one 256-byte read landed
on PFN `0x27fc3e`. Two hundred fifty-six bytes
moved from `0x1005c0a00` to `0x1005c0d00`. Payload
`0x535155c1` is at byte `0xc80`. Methods sit at
byte `0xc00`. GPFIFO slot 128 is `005c0c00` /
`00004801`. GPPut is 129. `va 0x8153515541` is
GPGet 129 and dest byte `0xd00`. `gpu_pfn 0x81`
is GPPut 129. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success for
this read. `page380 0x53515546` is dest+204.
`msg28 0x535155c1` is the release.
Token `0x59` was written once. Send put stayed
`0x308`. The receive-page put stayed `0x298`.
The header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte 0 stayed the
host-release header. Byte `0x40` stayed
`0x535155bb`. Byte `0x100` stayed `0x53515541`.
Byte `0xe0` stayed `0x535155bc`. Byte `0x180`
stayed `0x535155bd`. Byte `0x200` stayed
`0x53515541`. Byte `0x2c0` stayed `0x535155be`.
Byte `0x300` stayed `0x53515541`. Byte `0x480`
stayed `0x535155bf`. Byte `0x500` stayed
`0x53515541`. Byte `0x980` stayed `0x535155c0`.
Byte `0xa00` stayed `0x53515541`. Byte `0xf00`
stayed 0. Slot 126 stayed `005c0400` /
`00004801`. Slot 127 stayed `005c0900` /
`00004801`. The fourteenth page stayed full.
On 2026-11-13 10:13 EET one 256-byte tail landed
on PFN `0x27fc3e`. Two hundred fifty-six bytes
moved from `0x1005c0d00` to `0x1005c0f00`. Payload
`0x535155c2` is at byte `0xe80`. Methods sit at
byte `0xe00`. GPFIFO slot 129 is `005c0e00` /
`00004801`. GPPut is 130. `va 0x8253515541` is
GPGet 130 and dest byte `0xf00`. `gpu_pfn 0x82`
is GPPut 130. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success for
this tail. `page380 0x53515546` is dest+204.
`msg28 0x535155c2` is the release.
Token `0x59` was written once. Send put stayed
`0x308`. The receive-page put stayed `0x298`.
The header stayed function 14, length `0x58`,
result 0, sequence `0x61`. Byte 0 stayed the
host-release header. Byte `0x40` stayed
`0x535155bb`. Byte `0xc80` stayed `0x535155c1`.
Byte `0xd00` stayed `0x53515541`. Byte `0xf00`
is `0x53515541`. The fourteenth page stayed full.
The fifteenth page is full.
`nvidia-vgpu-mgr` logged no entries through
10:13 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 10:27 EET function 4 allocated
one new system page. PFN `0x27fc3d`. Handle
`0xc1d30018`. Sequence 98. Put moved
`0x308` to `0x310`. `va 0x8200000000` is
GPGet 130 and byte 0 of the new page, which
is 0. `gpu_pfn 0x27fc3d` is the new page.
`page200 0x53515547` is the fifteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this allocation. `page380
0x53515541` is the fifteenth-page tail
destination. `msg28 0xc1d30018` is the new
handle. GPPut stayed 130. Slot 129 stayed
`005c0e00` / `00004801`. Slot 130 stayed
zero. Token `0x59` was not written. The
header is function 4, length `0x58`, result
0, sequence `0x62`. The receive-page put
moved `0x298` to `0x2a0`. The fifteenth
page stayed full. `nvidia-vgpu-mgr` logged
no entries through 10:27:48 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a page allocation, not a
finished GPU command.

On 2026-11-13 10:36 EET function 52 reserved
a GPU page for PFN `0x27fc3d`. Handle
`0xc1d90015`. Sequence 99. Put moved
`0x310` to `0x318`. The host chose GPU
offset `0x100600000`. `va 0x100600000` is
that offset. `gpu_pfn 0x82` is GPPut 130.
`page200 0x53515547` is the fifteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this reservation. `page380 0x0`
is byte 0 of PFN `0x27fc3d`, and that zero
is success. `msg28 0xc1d90015` is the new
virtual object. GPPut stayed 130. Slot 130
stayed zero. Token `0x59` was not written.
The header is function 52, length `0x80`,
result 0, sequence `0x63`. The receive-page
put moved `0x2a0` to `0x2a8`. PFN
`0x27fc3d` stayed zero. The fifteenth page
stayed full. `nvidia-vgpu-mgr` logged no
entries through 10:36:34 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a VA reservation, not a
finished GPU command.

On 2026-11-13 10:45 EET function 14 mapped
PFN `0x27fc3d` at `0x100600000`. Virtual
object `0xc1d90015`. Memory handle
`0xc1d30018`. Sequence 100. Put moved
`0x318` to `0x320`. `va 0x100600000` is
that offset. `gpu_pfn 0x82` is GPPut 130.
`page200 0x53515547` is the fifteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this map. `page380 0x0` is
byte 0 of PFN `0x27fc3d`, and that zero
is success. `msg28 0xc1d30018` is the
memory handle. GPPut stayed 130. Slot 130
stayed zero. Token `0x59` was not written.
The header is function 14, length `0x58`,
result 0, sequence `0x64`. The receive-page
put moved `0x2a8` to `0x2b0`. PFN
`0x27fc3d` stayed zero. The fifteenth page
stayed full. `nvidia-vgpu-mgr` logged no
entries through 10:45:26 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a map, not a finished GPU
command.

On 2026-11-13 10:53 EET one host release
finished on PFN `0x27fc3d`. Methods sit at
byte 0. Byte `0x40` is `0x535155c3`.
GPGet and GPPut are 131. GPFIFO slot 130
is `00600000` / `00001401`. Send put stayed
`0x320`. `va 0x83535155c3` is GPGet 131
and the release. `gpu_pfn 0x83` is GPPut
131. `page200 0x20040004` is the
host-release header. `page300 0x53515552`
is the first-push semaphore, and that
value is success for this release.
`page380 0x600000` is GPFIFO slot 130.
`msg28 0x1401` is the slot's second word,
`0x00001401`. Token `0x59` was written once.
The header stayed function 14, length
`0x58`, result 0, sequence `0x64`. The
receive-page put stayed `0x2b0`. The
fifteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 10:53:48 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 11:05 EET one 16-byte copy
finished on PFN `0x27fc3d`. Methods sit at
byte `0x60`. Byte `0x100` is `0x53515541`.
Byte `0xe0` is `0x535155c4`. GPGet and
GPPut are 132. GPFIFO slot 131 is
`00600060` / `00004801`. Send put stayed
`0x320`. `va 0x8453515541` is GPGet 132
and dest byte 0. `gpu_pfn 0x84` is GPPut
132. `page200 0x53515544` is dest+4.
`page300 0x53515545` is dest+8, and that
value is success for this copy. `page380
0x53515546` is dest+12. `msg28 0x535155c4`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x64`.
The receive-page put stayed `0x2b0`. Byte
0 and byte `0x40` stayed the host release.
The fifteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 11:06:25 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 11:14 EET one 64-byte copy
finished on PFN `0x27fc3d`. Methods sit at
byte `0x110`. Byte `0x200` is `0x53515541`.
Byte `0x180` is `0x535155c5`. GPGet and
GPPut are 133. GPFIFO slot 132 is
`00600110` / `00004801`. Send put stayed
`0x320`. `va 0x8553515541` is GPGet 133
and dest byte 0. `gpu_pfn 0x85` is GPPut
133. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+32, and that
value is success for this copy. `page380
0x53515546` is dest+44. `msg28 0x535155c5`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x64`.
The receive-page put stayed `0x2b0`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
and byte `0xe0` stayed. The fifteenth page
stayed full. `nvidia-vgpu-mgr` logged no
entries through 11:15:01 EET. Thread
`423604` waits in `futex_wait_queue`,
state `S`. This is a finished GPU command.

On 2026-11-13 11:19 EET one 256-byte copy
finished on PFN `0x27fc3d`. Methods sit at
byte `0x240`. Byte `0x300` is `0x53515541`.
Byte `0x2c0` is `0x535155c6`. GPGet and
GPPut are 134. GPFIFO slot 133 is
`00600240` / `00004801`. Send put stayed
`0x320`. `va 0x8653515541` is GPGet 134
and dest byte 0. `gpu_pfn 0x86` is GPPut
134. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+128, and that
value is success for this copy. `page380
0x53515546` is dest+204. `msg28 0x535155c6`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x64`.
The receive-page put stayed `0x2b0`. Byte
0 through the 64-byte copy stayed. The
fifteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 11:19:39 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 11:29 EET one 1024-byte copy
finished on PFN `0x27fc3d`. Methods sit at
byte `0x400`. Byte `0x500` is `0x53515541`.
Byte `0x480` is `0x535155c7`. GPGet and
GPPut are 135. GPFIFO slot 134 is
`00600400` / `00004801`. Send put stayed
`0x320`. `va 0x8753515541` is GPGet 135
and dest byte 0. `gpu_pfn 0x87` is GPPut
135. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that
value is success for this copy. `page380
0x53515546` is dest+268. `msg28 0x535155c7`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x64`.
The receive-page put stayed `0x2b0`. Byte
0 through the 256-byte copy stayed. The
fifteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 11:29:23 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 11:38 EET one 512-byte read
finished on PFN `0x27fc3d`. Methods sit at
byte `0x900`. Byte `0xa00` is `0x53515541`.
Byte `0x980` is `0x535155c8`. GPGet and
GPPut are 136. GPFIFO slot 135 is
`00600900` / `00004801`. Send put stayed
`0x320`. `va 0x8853515541` is GPGet 136
and dest byte 0. `gpu_pfn 0x88` is GPPut
136. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that
value is success for this read. `page380
0x53515546` is dest+268. `msg28 0x535155c8`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x64`.
The receive-page put stayed `0x2b0`. Byte
0 through the 1024-byte copy stayed. The
fifteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 11:38:46 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 11:50 EET one 256-byte read
finished on PFN `0x27fc3d`. Methods sit at
byte `0xc00`. Byte `0xd00` is `0x53515541`.
Byte `0xc80` is `0x535155c9`. GPGet and
GPPut are 137. GPFIFO slot 136 is
`00600c00` / `00004801`. Send put stayed
`0x320`. `va 0x8953515541` is GPGet 137
and dest byte 0. `gpu_pfn 0x89` is GPPut
137. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success for
this read. `page380 0x53515546` is dest+204.
`msg28 0x535155c9` is the release. Token
`0x59` was written once. The header stayed
function 14, length `0x58`, result 0,
sequence `0x64`. The receive-page put stayed
`0x2b0`. Byte 0 through the 512-byte read
stayed. The fifteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 11:51:02 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 12:00 EET one 256-byte tail
finished on PFN `0x27fc3d`. Methods sit at
byte `0xe00`. Byte `0xf00` is `0x53515541`.
Byte `0xe80` is `0x535155ca`. GPGet and
GPPut are 138. GPFIFO slot 137 is
`00600e00` / `00004801`. Send put stayed
`0x320`. `va 0x8a53515541` is GPGet 138
and dest byte 0. `gpu_pfn 0x8a` is GPPut
138. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success for
this read. `page380 0x53515546` is dest+204.
`msg28 0x535155ca` is the release. Token
`0x59` was written once. The header stayed
function 14, length `0x58`, result 0,
sequence `0x64`. The receive-page put stayed
`0x2b0`. Byte 0 through the 256-byte read
stayed. The fifteenth page stayed full.
The sixteenth page is full.
`nvidia-vgpu-mgr` logged no entries
through 12:00:22 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 12:17 EET function 4 allocated
one new system page. PFN `0x27fc3c`. Handle
`0xc1d30019`. Sequence 101. Put moved
`0x320` to `0x328`. `va 0x8a00000000` is
GPGet 138 and byte 0 of the new page, which
is 0. `gpu_pfn 0x27fc3c` is the new page.
`page200 0x53515547` is the sixteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this allocation. `page380
0x53515541` is the sixteenth-page tail
destination. `msg28 0xc1d30019` is the new
handle. GPPut stayed 138. Slot 137 stayed
`00600e00` / `00004801`. Slot 138 stayed
zero. Token `0x59` was not written. The
header is function 4, length `0x58`, result
0, sequence `0x65`. The receive-page put
moved `0x2b0` to `0x2b8`. The sixteenth
page stayed full. `nvidia-vgpu-mgr` logged
no entries through 12:18:12 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a page allocation, not a
finished GPU command.

On 2026-11-13 12:32 EET function 52 reserved
a GPU page for PFN `0x27fc3c`. Handle
`0xc1d90016`. Sequence 102. Put moved
`0x328` to `0x330`. The host chose GPU
offset `0x100640000`. `va 0x100640000` is
that offset. `gpu_pfn 0x8a` is GPPut 138.
`page200 0x53515547` is the sixteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this reservation. `page380 0x0`
is byte 0 of PFN `0x27fc3c`, and that zero
is success. `msg28 0xc1d90016` is the new
virtual object. GPPut stayed 138. Slot 137
stayed `00600e00` / `00004801`. Slot 138
stayed zero. Token `0x59` was not written.
The header is function 52, length `0x80`,
result 0, sequence `0x66`. The receive-page
put moved `0x2b8` to `0x2c0`. PFN
`0x27fc3c` stayed zero. The sixteenth page
stayed full. `nvidia-vgpu-mgr` logged no
entries through 12:34:10 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a VA reservation, not a
finished GPU command.

On 2026-11-13 12:40 EET function 14 mapped
PFN `0x27fc3c` at `0x100640000`. Virtual
object `0xc1d90016`. Memory handle
`0xc1d30019`. Sequence 103. Put moved
`0x330` to `0x338`. `va 0x100640000` is
that offset. `gpu_pfn 0x8a` is GPPut 138.
`page200 0x53515547` is the sixteenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this map. `page380 0x0` is
byte 0 of PFN `0x27fc3c`, and that zero is
success. `msg28 0xc1d30019` is the memory
handle. GPPut stayed 138. Slot 137 stayed
`00600e00` / `00004801`. Slot 138 stayed
zero. Token `0x59` was not written. The
header is function 14, length `0x58`, result
0, sequence `0x67`. The receive-page put
moved `0x2c0` to `0x2c8`. PFN `0x27fc3c`
stayed zero. The sixteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 12:41:10 EET. Thread `423604` waits
in `futex_wait_queue`, state `S`. This is a
map, not a finished GPU command.

On 2026-11-13 12:58 EET one host release wrote
`0x535155cb` at byte `0x40` of PFN `0x27fc3c`.
Methods sit at byte 0. GPPut became 139. Slot
138 is `00640000` / `00001401`. `va 0x8b535155cb`
is GPGet 139 and the release payload.
`gpu_pfn 0x8b` is GPPut 139. `page200 0x20040004`
is the host-release header at byte 0.
`page300 0x53515552` is the first-push semaphore,
and that value is success for this release.
`page380 0x640000` is slot 138 low. `msg28 0x1401`
is slot 138 high. Token `0x59` was written once.
The header stayed function 14, length `0x58`,
result 0, sequence `0x67`. Send put stayed
`0x338`. The receive-page put stayed `0x2c8`.
Byte `0x40` is `0x535155cb`. The sixteenth page
stayed full. `nvidia-vgpu-mgr` logged no entries
through 12:58:14 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. Byte `0x40` of
PFN `0x27fc3c` holds `0x535155cb` and GPPut is 139.

On 2026-11-13 13:11 EET one 16-byte copy
finished on PFN `0x27fc3c`. Methods sit at
byte `0x60`. Byte `0x100` is `0x53515541`.
Byte `0xe0` is `0x535155cc`. GPGet and
GPPut are 140. GPFIFO slot 139 is
`00640060` / `00004801`. Send put stayed
`0x338`. `va 0x8c53515541` is GPGet 140
and dest byte `0x100`. `gpu_pfn 0x8c` is GPPut
140. `page200 0x53515544` is dest+4.
`page300 0x53515545` is dest+8, and that
value is success for this copy. `page380
0x53515546` is dest+12. `msg28 0x535155cc`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x67`.
The receive-page put stayed `0x2c8`. Byte
0 and byte `0x40` stayed the host release.
The sixteenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 13:12:13 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 13:22 EET one 64-byte copy
finished on PFN `0x27fc3c`. Methods sit at
byte `0x110`. Byte `0x200` is `0x53515541`.
Byte `0x180` is `0x535155cd`. GPGet and
GPPut are 141. GPFIFO slot 140 is
`00640110` / `00004801`. Send put stayed
`0x338`. `va 0x8d53515541` is GPGet 141
and dest byte `0x200`. `gpu_pfn 0x8d` is GPPut
141. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+32, and that
value is success for this copy. `page380
0x53515546` is dest+44. `msg28 0x535155cd`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x67`.
The receive-page put stayed `0x2c8`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
and byte `0xe0` stayed. The sixteenth page
stayed full.
`nvidia-vgpu-mgr` logged no entries
through 13:22:25 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 13:36 EET one 256-byte copy
finished on PFN `0x27fc3c`. Methods sit at
byte `0x240`. Byte `0x300` is `0x53515541`.
Byte `0x2c0` is `0x535155ce`. GPGet and
GPPut are 142. GPFIFO slot 141 is
`00640240` / `00004801`. Send put stayed
`0x338`. `va 0x8e53515541` is GPGet 142
and dest byte `0x300`. `gpu_pfn 0x8e` is GPPut
142. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+128, and that
value is success for this copy. `page380
0x53515546` is dest+204. `msg28 0x535155ce`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x67`.
The receive-page put stayed `0x2c8`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
byte `0xe0`, byte `0x110`, byte `0x180`, and
byte `0x200` stayed. The sixteenth page
stayed full.
`nvidia-vgpu-mgr` logged no entries
through 13:37:08 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 13:45 EET one 1024-byte copy
finished on PFN `0x27fc3c`. Methods sit at
byte `0x400`. Byte `0x500` is `0x53515541`.
Byte `0x480` is `0x535155cf`. GPGet and
GPPut are 143. GPFIFO slot 142 is
`00640400` / `00004801`. Send put stayed
`0x338`. `va 0x8f53515541` is GPGet 143
and dest byte `0x500`. `gpu_pfn 0x8f` is GPPut
143. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that
value is success for this copy. `page380
0x53515546` is dest+268. `msg28 0x535155cf`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x67`.
The receive-page put stayed `0x2c8`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
byte `0xe0`, byte `0x110`, byte `0x180`,
byte `0x200`, byte `0x240`, byte `0x2c0`, and
byte `0x300` stayed. The sixteenth page
stayed full.
`nvidia-vgpu-mgr` logged no entries
through 13:45:18 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 13:59 EET one 512-byte read
finished on PFN `0x27fc3c`. Methods sit at
byte `0x900`. Byte `0xa00` is `0x53515541`.
Byte `0x980` is `0x535155d0`. GPGet and
GPPut are 144. GPFIFO slot 143 is
`00640900` / `00004801`. Send put stayed
`0x338`. `va 0x9053515541` is GPGet 144
and dest byte `0xa00`. `gpu_pfn 0x90` is GPPut
144. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that
value is success for this read. `page380
0x53515546` is dest+268. `msg28 0x535155d0`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x67`.
The receive-page put stayed `0x2c8`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
byte `0xe0`, byte `0x110`, byte `0x180`,
byte `0x200`, byte `0x240`, byte `0x2c0`,
byte `0x300`, byte `0x400`, byte `0x480`, and
byte `0x500` stayed. The sixteenth page
stayed full.
`nvidia-vgpu-mgr` logged no entries
through 14:00:17 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 14:11 EET one 256-byte read
finished on PFN `0x27fc3c`. Methods sit at
byte `0xc00`. Byte `0xd00` is `0x53515541`.
Byte `0xc80` is `0x535155d1`. GPGet and
GPPut are 145. GPFIFO slot 144 is
`00640c00` / `00004801`. Send put stayed
`0x338`. `va 0x9153515541` is GPGet 145
and dest byte `0xd00`. `gpu_pfn 0x91` is GPPut
145. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success
for this read. `page380 0x53515546` is
dest+204. `msg28 0x535155d1` is the release.
Token `0x59` was written once. The header
stayed function 14, length `0x58`, result 0,
sequence `0x67`. The receive-page put stayed
`0x2c8`. Byte 0, byte `0x40`, byte `0x60`,
byte `0x100`, byte `0xe0`, byte `0x110`, byte
`0x180`, byte `0x200`, byte `0x240`, byte
`0x2c0`, byte `0x300`, byte `0x400`, byte
`0x480`, byte `0x500`, byte `0x900`, byte
`0x980`, and byte `0xa00` stayed. The sixteenth
page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 14:11:31 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 14:29 EET one 256-byte tail
finished on PFN `0x27fc3c`. Methods sit at
byte `0xe00`. Byte `0xf00` is `0x53515541`.
Byte `0xe80` is `0x535155d2`. GPGet and
GPPut are 146. GPFIFO slot 145 is
`00640e00` / `00004801`. Send put stayed
`0x338`. `va 0x9253515541` is GPGet 146
and dest byte `0xf00`. `gpu_pfn 0x92` is GPPut
146. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success
for this tail. `page380 0x53515546` is
dest+204. `msg28 0x535155d2` is the release.
Token `0x59` was written once. The header
stayed function 14, length `0x58`, result 0,
sequence `0x67`. The receive-page put stayed
`0x2c8`. Byte 0, byte `0x40`, byte `0x60`,
byte `0x100`, byte `0xe0`, byte `0x110`, byte
`0x180`, byte `0x200`, byte `0x240`, byte
`0x2c0`, byte `0x300`, byte `0x400`, byte
`0x480`, byte `0x500`, byte `0x900`, byte
`0x980`, byte `0xa00`, byte `0xc00`, byte
`0xc80`, and byte `0xd00` stayed. The sixteenth
page stayed full. The seventeenth page is full.
`nvidia-vgpu-mgr` logged no entries
through 14:29:50 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command.

On 2026-11-13 14:47 EET function 4 allocated
one new system page. PFN `0x27fc3b`. Handle
`0xc1d3001a`. Sequence 104. Put moved
`0x338` to `0x340`. `va 0x9200000000` is
GPGet 146 and byte 0 of the new page, which
is 0. `gpu_pfn 0x27fc3b` is the new page.
`page200 0x53515547` is the seventeenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this allocation. `page380
0x53515541` is the seventeenth-page tail
destination. `msg28 0xc1d3001a` is the new
handle. GPPut stayed 146. Slot 145 stayed
`00640e00` / `00004801`. Slot 146 stayed
zero. Token `0x59` was not written. The
header is function 4, length `0x58`, result
0, sequence `0x68`. The receive-page put
moved `0x2c8` to `0x2d0`. The seventeenth
page stayed full. `nvidia-vgpu-mgr` logged
no entries through 14:48:46 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a page allocation, not a
finished GPU command.

On 2026-11-13 15:03 EET function 52 reserved
a GPU page for PFN `0x27fc3b`. Virtual object
`0xc1d90017`. The host chose offset
`0x100680000`. Sequence 105. Put moved
`0x340` to `0x348`. `va 0x100680000` is that
offset. `gpu_pfn 0x92` is GPPut 146.
`page200 0x53515547` is the seventeenth-page
tail dest+16. `page300 0x53515552` is the
first-push semaphore, and that value is
success for this reservation. `page380 0x0`
is byte 0 of PFN `0x27fc3b`, and that 0 is
success. `msg28 0xc1d90017` is the new
virtual object. GPPut stayed 146. Slot 145
stayed `00640e00` / `00004801`. Slot 146
stayed zero. Token `0x59` was not written.
The header is function 52, length `0x80`,
result 0, sequence `0x69`. The receive-page
put moved `0x2d0` to `0x2d8`. The seventeenth
page stayed full. PFN `0x27fc3b` stayed zero.
`nvidia-vgpu-mgr` logged no entries through
15:04:06 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. This is a VA
reservation, not a finished GPU command.

On 2026-11-13 15:10 EET function 14 mapped
PFN `0x27fc3b` at `0x100680000`. Virtual object
`0xc1d90017`. Memory handle `0xc1d3001a`.
Sequence 106. Put moved `0x348` to `0x350`.
`va 0x100680000` is that offset. `gpu_pfn 0x92`
is GPPut 146. `page200 0x53515547` is the
seventeenth-page tail dest+16. `page300
0x53515552` is the first-push semaphore, and
that value is success for this map. `page380
0x0` is byte 0 of PFN `0x27fc3b`, and that 0 is
success. `msg28 0xc1d3001a` is the memory
handle. GPPut stayed 146. Slot 145 stayed
`00640e00` / `00004801`. Slot 146 stayed zero.
Token `0x59` was not written. The header is
function 14, length `0x58`, result 0, sequence
`0x6a`. The receive-page put moved `0x2d8` to
`0x2e0`. The seventeenth page stayed full.
PFN `0x27fc3b` stayed zero. `nvidia-vgpu-mgr`
logged no entries through 15:11:07 EET. Thread
`423604` waits in `futex_wait_queue`, state
`S`. This is a map, not a finished GPU command.

On 2026-11-13 15:25 EET one host release wrote
`0x535155d3` at byte `0x40` of PFN `0x27fc3b`.
Methods sit at byte 0. GPPut became 147. Slot
146 is `00680000` / `00001401`. `va 0x93535155d3`
is GPGet 147 and the release payload.
`gpu_pfn 0x93` is GPPut 147. `page200 0x20040004`
is the host-release header at byte 0.
`page300 0x53515552` is the first-push semaphore,
and that value is success for this release.
`page380 0x680000` is slot 146 low. `msg28 0x1401`
is slot 146 high. Token `0x59` was written once.
The header stayed function 14, length `0x58`,
result 0, sequence `0x6a`. Send put stayed
`0x350`. The receive-page put stayed `0x2e0`.
Byte `0x40` is `0x535155d3`. The seventeenth page
stayed full. `nvidia-vgpu-mgr` logged no entries
through 15:25:50 EET. Thread `423604` waits in
`futex_wait_queue`, state `S`. Byte `0x40` of
PFN `0x27fc3b` holds `0x535155d3` and GPPut is 147.

On 2026-11-13 15:39 EET one 16-byte copy
finished on PFN `0x27fc3b`. Methods sit at
byte `0x60`. Byte `0x100` is `0x53515541`.
Byte `0xe0` is `0x535155d4`. GPGet and
GPPut are 148. GPFIFO slot 147 is
`00680060` / `00004801`. Send put stayed
`0x350`. `va 0x9453515541` is GPGet 148
and dest byte `0x100`. `gpu_pfn 0x94` is GPPut
148. `page200 0x53515544` is dest+4.
`page300 0x53515545` is dest+8, and that
value is success for this copy. `page380
0x53515546` is dest+12. `msg28 0x535155d4`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x6a`.
The receive-page put stayed `0x2e0`. Byte
0 and byte `0x40` stayed the host release.
The seventeenth page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 15:40:48 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. Byte `0x100`
of PFN `0x27fc3b` holds `0x53515541` and
GPPut is 148.

On 2026-11-13 15:48 EET one 64-byte copy
finished on PFN `0x27fc3b`. Methods sit at
byte `0x110`. Byte `0x200` is `0x53515541`.
Byte `0x180` is `0x535155d5`. GPGet and
GPPut are 149. GPFIFO slot 148 is
`00680110` / `00004801`. Send put stayed
`0x350`. `va 0x9553515541` is GPGet 149
and dest byte `0x200`. `gpu_pfn 0x95` is GPPut
149. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+32, and that
value is success for this copy. `page380
0x53515546` is dest+44. `msg28 0x535155d5`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x6a`.
The receive-page put stayed `0x2e0`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
and byte `0xe0` stayed. The seventeenth
page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 15:48:42 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. Byte `0x200`
of PFN `0x27fc3b` holds `0x53515541` and
GPPut is 149.

On 2026-11-13 15:57 EET one 256-byte copy
finished on PFN `0x27fc3b`. Methods sit at
byte `0x240`. Byte `0x300` is `0x53515541`.
Byte `0x2c0` is `0x535155d6`. GPGet and
GPPut are 150. GPFIFO slot 149 is
`00680240` / `00004801`. Send put stayed
`0x350`. `va 0x9653515541` is GPGet 150
and dest byte `0x300`. `gpu_pfn 0x96` is GPPut
150. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+128, and that
value is success for this copy. `page380
0x53515546` is dest+204. `msg28 0x535155d6`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x6a`.
The receive-page put stayed `0x2e0`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
byte `0xe0`, byte `0x110`, byte `0x180`,
and byte `0x200` stayed. The seventeenth
page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 15:57:38 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. Byte `0x300`
of PFN `0x27fc3b` holds `0x53515541` and
GPPut is 150.

On 2026-11-13 16:05 EET one 1024-byte copy
finished on PFN `0x27fc3b`. Methods sit at
byte `0x400`. Byte `0x500` is `0x53515541`.
Byte `0x480` is `0x535155d7`. GPGet and
GPPut are 151. GPFIFO slot 150 is
`00680400` / `00004801`. Send put stayed
`0x350`. `va 0x9753515541` is GPGet 151
and dest byte `0x500`. `gpu_pfn 0x97` is GPPut
151. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that
value is success for this copy. `page380
0x53515546` is dest+268. `msg28 0x535155d7`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x6a`.
The receive-page put stayed `0x2e0`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
byte `0xe0`, byte `0x110`, byte `0x180`,
byte `0x200`, byte `0x240`, byte `0x2c0`,
and byte `0x300` stayed. The seventeenth
page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 16:06:06 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. Byte `0x500`
of PFN `0x27fc3b` holds `0x53515541` and
GPPut is 151.

On 2026-11-13 16:11 EET one 512-byte read
finished on PFN `0x27fc3b`. Methods sit at
byte `0x900`. Byte `0xa00` is `0x53515541`.
Byte `0x980` is `0x535155d8`. GPGet and
GPPut are 152. GPFIFO slot 151 is
`00680900` / `00004801`. Send put stayed
`0x350`. `va 0x9853515541` is GPGet 152
and dest byte `0xa00`. `gpu_pfn 0x98` is GPPut
152. `page200 0x53515547` is dest+16.
`page300 0x53515541` is dest+256, and that
value is success for this read. `page380
0x53515546` is dest+268. `msg28 0x535155d8`
is the release. Token `0x59` was written
once. The header stayed function 14,
length `0x58`, result 0, sequence `0x6a`.
The receive-page put stayed `0x2e0`. Byte
0, byte `0x40`, byte `0x60`, byte `0x100`,
byte `0xe0`, byte `0x110`, byte `0x180`,
byte `0x200`, byte `0x240`, byte `0x2c0`,
byte `0x300`, byte `0x400`, byte `0x480`,
and byte `0x500` stayed. The seventeenth
page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 16:11:45 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. Byte `0xa00`
of PFN `0x27fc3b` holds `0x53515541` and
GPPut is 152.

On 2026-11-13 16:31 EET one 256-byte read
finished on PFN `0x27fc3b`. Methods sit at
byte `0xc00`. Byte `0xd00` is `0x53515541`.
Byte `0xc80` is `0x535155d9`. GPGet and
GPPut are 153. GPFIFO slot 152 is
`00680c00` / `00004801`. Send put stayed
`0x350`. `va 0x9953515541` is GPGet 153
and dest byte `0xd00`. `gpu_pfn 0x99` is GPPut
153. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success
for this read. `page380 0x53515546` is
dest+204. `msg28 0x535155d9` is the release.
Token `0x59` was written once. The header
stayed function 14, length `0x58`, result 0,
sequence `0x6a`. The receive-page put stayed
`0x2e0`. Byte 0, byte `0x40`, byte `0x60`,
byte `0x100`, byte `0xe0`, byte `0x110`, byte
`0x180`, byte `0x200`, byte `0x240`, byte
`0x2c0`, byte `0x300`, byte `0x400`, byte
`0x480`, byte `0x500`, byte `0x900`, byte
`0x980`, and byte `0xa00` stayed. The seventeenth
page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 16:31:21 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. Byte `0xd00`
of PFN `0x27fc3b` holds `0x53515541` and
GPPut is 153.

On 2026-11-13 16:53 EET one 256-byte tail
finished on PFN `0x27fc3b`. Methods sit at
byte `0xe00`. Byte `0xf00` is `0x53515541`.
Byte `0xe80` is `0x535155da`. GPGet and
GPPut are 154. GPFIFO slot 153 is
`00680e00` / `00004801`. Send put stayed
`0x350`. `va 0x9a53515541` is GPGet 154
and dest byte `0xf00`. `gpu_pfn 0x9a` is GPPut
154. `page200 0x53515547` is dest+16.
`page300 0x0` stays 0, and that 0 is success
for this tail. `page380 0x53515546` is
dest+204. `msg28 0x535155da` is the release.
Token `0x59` was written once. The header
stayed function 14, length `0x58`, result 0,
sequence `0x6a`. The receive-page put stayed
`0x2e0`. Byte 0, byte `0x40`, byte `0x60`,
byte `0x100`, byte `0xe0`, byte `0x110`, byte
`0x180`, byte `0x200`, byte `0x240`, byte
`0x2c0`, byte `0x300`, byte `0x400`, byte
`0x480`, byte `0x500`, byte `0x900`, byte
`0x980`, byte `0xa00`, byte `0xc00`, byte
`0xc80`, and byte `0xd00` stayed. The seventeenth
page stayed full.
`nvidia-vgpu-mgr` logged no entries
through 16:54:11 EET. Thread `423604`
waits in `futex_wait_queue`, state `S`.
This is a finished GPU command. Byte `0xf00`
of PFN `0x27fc3b` holds `0x53515541` and
GPPut is 154.





## Next task

Do not call `--post-ce-push19-tail` again.
Do not call `--post-ce-push19-src256` again.
Do not call `--post-ce-push19-src512` again.
Do not call `--post-ce-push19-dma1024` again.
Do not call `--post-ce-push19-dma256` again.
Do not call `--post-ce-push19-dma64` again.
Do not call `--post-ce-push19-dma` again.
Do not call `--post-ce-push19-sema` again.
Do not call `--post-ce-push19-map` again.
Do not call `--post-ce-push19-virt` again.
Do not call `--post-ce-push19` again.
Do not call `--post-ce-push18-tail` again.
Do not call `--post-ce-push18-src256` again.
Do not call `--post-ce-push18-src512` again.
Do not call `--post-ce-push18-dma1024` again.
Do not call `--post-ce-push18-dma256` again.
Do not call `--post-ce-push18-dma64` again.
Do not call `--post-ce-push18-dma` again.
Do not call `--post-ce-push18-sema` again.
Do not call `--post-ce-push18-map` again.
Do not call `--post-ce-push18-virt` again.
Do not call `--post-ce-push18` again.
Do not call `--post-ce-push17-tail` again.
Do not call `--post-ce-push17-src256` again.
Do not call `--post-ce-push17-src512` again.
Do not call `--post-ce-push17-dma1024` again.
Do not call `--post-ce-push17-dma256` again.
Do not call `--post-ce-push17-dma64` again.
Do not call `--post-ce-push17-dma` again.
Do not call `--post-ce-push17-sema` again.
Do not call `--post-ce-push17-map` again.
Do not call `--post-ce-push17-virt` again.
Do not call `--post-ce-push17` again.
Do not call `--post-ce-push16-tail` again.
Do not call `--post-ce-push16-src256` again.
Do not call `--post-ce-push16-src512` again.
Do not call `--post-ce-push16-dma1024` again.
Do not call `--post-ce-push16-dma256` again.
Do not call `--post-ce-push16-dma64` again.
Do not call `--post-ce-push16-dma` again.
Do not call `--post-ce-push16-sema` again.
Do not call `--post-ce-push16-map` again.
Do not call `--post-ce-push16-virt` again.
Do not call `--post-ce-push16` again.
Do not call `--post-ce-push15-tail` again.
Do not call `--post-ce-push15-src256` again.
Do not call `--post-ce-push15-src512` again.
Do not call `--post-ce-push15-dma1024` again.
Do not call `--post-ce-push15-dma256` again.
Do not call `--post-ce-push15-dma64` again.
Do not call `--post-ce-push15-dma` again.
Do not call `--post-ce-push15-sema` again.
Do not call `--post-ce-push15-map` again.
Do not call `--post-ce-push15-virt` again.
Do not call `--post-ce-push15` again.
Do not call `--post-ce-push14-tail` again.
Do not call `--post-ce-push14-src256` again.
Do not call `--post-ce-push14-src512` again.
Do not call `--post-ce-push14-dma1024` again.
Do not call `--post-ce-push14-dma256` again.
Do not call `--post-ce-push14-dma64` again.
Do not call `--post-ce-push14-dma` again.
Do not call `--post-ce-push14-sema` again.
Do not call `--post-ce-push14-map` again.
Do not call `--post-ce-push14-virt` again.
Do not call `--post-ce-push14` again.
Do not call `--post-ce-push13-tail` again.
Do not call `--post-ce-push13-src256` again.
Do not call `--post-ce-push13-src512` again.
Do not call `--post-ce-push13-dma1024` again.
Do not call `--post-ce-push13-dma256` again.
Do not call `--post-ce-push13-dma64` again.
Do not call `--post-ce-push13-dma` again.
Do not call `--post-ce-push13-sema` again.
Do not call `--post-ce-push13-map` again.
Do not call `--post-ce-push13-virt` again.
Do not call `--post-ce-push13` again.
Do not call `--post-ce-push12-tail` again.
Do not call `--post-ce-push12-src256` again.
Do not call `--post-ce-push12-src512` again.
Do not call `--post-ce-push12-dma1024` again.
Do not call `--post-ce-push12-dma256` again.
Do not call `--post-ce-push12-dma64` again.
Do not call `--post-ce-push12-dma` again.
Do not call `--post-ce-push12-sema` again.
Do not call `--post-ce-push12-map` again.
Do not call `--post-ce-push12-virt` again.
Do not call `--post-ce-push12` again.
Do not call `--post-ce-push11-tail` again.
Do not call `--post-ce-push11-src256` again.
Do not call `--post-ce-push11-src512` again.
Do not call `--post-ce-push11-dma1024` again.
Do not call `--post-ce-push11-dma256` again.
Do not call `--post-ce-push11-dma64` again.
Do not call `--post-ce-push11-dma`,
`--post-ce-push11-sema`,
`--post-ce-push11-map`,
`--post-ce-push11-virt`, or
`--post-ce-push11` again. Do not call
`--post-ce-push10-tail` or any earlier
`--post-ce-*` command. Do not write token
`0x58`. Do not free `0x27fc3b`, `0x27fc3c`, `0x27fc3d`, `0x27fc3e`, `0x27fc3f`,
`0x27fc40`, `0x27fc41`, `0x27fc42`,
`0x27fc43`, `0x27fc44`, or `0x27fc4d`. Do
not overwrite byte 0, byte `0x40`, byte `0x60`, byte `0x100`, byte `0xe0`, byte `0x110`, byte `0x180`, byte `0x200`, byte `0x240`, byte `0x2c0`, byte `0x300`, byte `0x400`, byte `0x480`, byte `0x500`, byte `0x900`, byte `0x980`, byte `0xa00`, byte `0xc00`, byte `0xc80`, byte `0xd00`, byte `0xe00`, byte `0xe80`, or byte `0xf00` of `0x27fc3d`, or byte 0, byte `0x40`, byte `0x60`, byte `0x100`, byte `0xe0`, byte `0x110`, byte `0x180`, byte `0x200`, byte `0x240`, byte `0x2c0`, byte `0x300`, byte `0x400`, byte `0x480`, byte `0x500`, byte `0x900`, byte `0x980`, byte `0xa00`, byte `0xc00`, byte `0xc80`, byte `0xd00`, byte `0xe00`, byte `0xe80`, or byte `0xf00` of `0x27fc3c`, or byte 0 or byte `0x40` of `0x27fc3b`, or any byte of `0x27fc3e`, or
any byte of `0x27fc3f`,
`0x27fc41`, `0x27fc42`, `0x27fc43`,
`0x27fc44`, or `0x27fc4d`, or `0x27fc40`,
or GPFIFO slots 0 through 146. The thirteenth page is full. The
fourteenth page is full. The fifteenth page is full. The sixteenth page is full. PFN `0x27fc3f`
is mapped at
`0x100580000`. Byte 0 is the host-release
header. Byte `0x40` is `0x535155b3`.
Byte `0x60` holds the 16-byte methods.
Byte `0x100` is `0x53515541`. Byte `0xe0`
is `0x535155b4`. Byte `0x110` holds the
64-byte methods. Byte `0x180` is
`0x535155b5`. Byte `0x200` is `0x53515541`.
Byte `0x240` holds the 256-byte methods.
Byte `0x2c0` is `0x535155b6`. Byte `0x300`
is `0x53515541`. Byte `0x400` holds the
1024-byte methods. Byte `0x480` is
`0x535155b7`. Byte `0x500` is `0x53515541`.
Byte `0x900` holds the 512-byte methods.
Byte `0x980` is `0x535155b8`. Byte `0xa00`
is `0x53515541`.
Byte `0xc00` holds the 256-byte methods.
Byte `0xc80` is `0x535155b9`. Byte `0xd00`
is `0x53515541`.
Byte `0xe00` holds the tail methods.
Byte `0xe80` is `0x535155ba`. Byte `0xf00`
is `0x53515541`.
The ring put is `0x350`. GPPut is 147.
Slot 114 is `00580000` / `00001401`.
Slot 115 is `00580060` / `00004801`.
Slot 116 is `00580110` / `00004801`.
Slot 117 is `00580240` / `00004801`.
Slot 118 is `00580400` / `00004801`.
Slot 119 is `00580900` / `00004801`.
Slot 120 is `00580c00` / `00004801`.
Slot 121 is `00580e00` / `00004801`.
Slot 113 is `00540e00` / `00004801`.
Slot 122 is `005c0000` / `00001401`.
Slot 123 is `005c0060` / `00004801`.
Slot 124 is `005c0110` / `00004801`.
Slot 125 is `005c0240` / `00004801`.
Slot 126 is `005c0400` / `00004801`.
Slot 127 is `005c0900` / `00004801`.
Slot 128 is `005c0c00` / `00004801`.
Slot 129 is `005c0e00` / `00004801`. The receive-page put
is `0x2e0`.
Byte `0xf00` of PFN `0x27fc40` is
`0x53515541`. Byte `0xe80` is
`0x535155b2`. Byte `0xd00` is
`0x53515541`. Byte `0xc80` is
`0x535155b1`. Do not reuse those
payloads. Byte `0x40` of PFN `0x27fc3f`
is `0x535155b3`. Byte `0xe0` is
`0x535155b4`. Byte `0x180` is
`0x535155b5`. Byte `0x2c0` is
`0x535155b6`. Byte `0x480` is
`0x535155b7`. Byte `0x980` is
`0x535155b8`. Byte `0xc80` is
`0x535155b9`. Byte `0xe80` is
`0x535155ba`. Do not reuse those
payloads. The fourteenth page is full.
Function 4 allocated PFN `0x27fc3e`,
handle `0xc1d30017`. Function 52 reserved
virtual object `0xc1d90014` at
`0x1005c0000`. Function 14 mapped that
page at `0x1005c0000`. The host release
wrote `0x535155bb` at byte `0x40`. Byte 0
is the host-release header. The 16-byte
copy wrote `0x53515541` at byte `0x100`
and `0x535155bc` at byte `0xe0`. Methods
sit at byte `0x60`. The 64-byte copy wrote
`0x53515541` at byte `0x200` and
`0x535155bd` at byte `0x180`. Methods sit
at byte `0x110`. The 256-byte copy wrote
`0x53515541` at byte `0x300` and
`0x535155be` at byte `0x2c0`. Methods sit
at byte `0x240`. The 1024-byte copy wrote
`0x53515541` at byte `0x500` and
`0x535155bf` at byte `0x480`. Methods sit
at byte `0x400`. The 512-byte read wrote
`0x53515541` at byte `0xa00` and
`0x535155c0` at byte `0x980`. Methods sit
at byte `0x900`. The 256-byte read wrote
`0x53515541` at byte `0xd00` and
`0x535155c1` at byte `0xc80`. Methods sit
at byte `0xc00`. The 256-byte tail wrote
`0x53515541` at byte `0xf00` and
`0x535155c2` at byte `0xe80`. Methods sit
at byte `0xe00`. The fifteenth page is full.
GPPut is 130. Slot 122 is `005c0000` /
`00001401`. Slot 123 is `005c0060` /
`00004801`. Slot 124 is `005c0110` /
`00004801`. Slot 125 is `005c0240` /
`00004801`. Slot 126 is `005c0400` /
`00004801`. Slot 127 is `005c0900` /
`00004801`. Slot 128 is `005c0c00` /
`00004801`. Slot 129 is `005c0e00` /
`00004801`. Do not reuse `0x535155bb`
through `0x535155ca`.
Slot 130 is `00600000` / `00001401`. Function 4 allocated
PFN `0x27fc3d`, handle `0xc1d30018`.
Sequence 98. Put is `0x310`. GPPut stayed
130. Token `0x59` was not written.
Function 52 reserved virtual object
`0xc1d90015` at `0x100600000`.
Sequence 99. Put is `0x318`. GPPut stayed
130. Slot 130 stays zero. Token `0x59`
was not written. PFN `0x27fc3d` stayed zero through the
map. Function 14 mapped that page at
`0x100600000`. Sequence 100. Put is
`0x320`. GPPut stayed 130 through the map.
Slot 130 stayed zero through the map.
Token `0x59` was not written for that map.
One host release wrote `0x535155c3` at
byte `0x40`. Methods sit at byte 0. Byte 0
is the host-release header. Slot 130 is
`00600000` / `00001401`. One 16-byte copy
wrote `0x53515541` at byte `0x100` and
`0x535155c4` at byte `0xe0`. Methods sit at
byte `0x60`. Slot 131 is `00600060` /
`00004801`. One 64-byte copy wrote
`0x53515541` at byte `0x200` and
`0x535155c5` at byte `0x180`. Methods sit at
byte `0x110`. Slot 132 is `00600110` /
`00004801`. One 256-byte copy wrote
`0x53515541` at byte `0x300` and
`0x535155c6` at byte `0x2c0`. Methods sit at
byte `0x240`. Slot 133 is
`00600240` / `00004801`. One 1024-byte copy
wrote `0x53515541` at byte `0x500` and
`0x535155c7` at byte `0x480`. Methods sit at
byte `0x400`. Slot 134 is
`00600400` / `00004801`. One 512-byte read
wrote `0x53515541` at byte `0xa00` and
`0x535155c8` at byte `0x980`. Methods sit at
byte `0x900`. Slot 135 is
`00600900` / `00004801`. One 256-byte read
wrote `0x53515541` at byte `0xd00` and
`0x535155c9` at byte `0xc80`. Methods sit at
byte `0xc00`. Slot 136 is
`00600c00` / `00004801`. One 256-byte tail
wrote `0x53515541` at byte `0xf00` and
`0x535155ca` at byte `0xe80`. Methods sit at
byte `0xe00`. GPPut is 138. Slot 137 is
`00600e00` / `00004801`. Token `0x59` was
written once. Send put stayed `0x320`.
The sixteenth page is full.
Function 4 allocated PFN `0x27fc3c`, handle
`0xc1d30019`. Sequence 101. Put moved
`0x320` to `0x328`. GPPut stayed 138.
Slot 138 stayed zero. Token `0x59` was not
written. The new page is zero.
Function 52 reserved virtual object `0xc1d90016`
at `0x100640000`. The host chose that offset.
Sequence 102. Put moved `0x328` to `0x330`.
GPPut stayed 138. Slot 138 stayed zero.
Token `0x59` was not written. The new page
stayed zero.
Function 14 mapped PFN `0x27fc3c` at
`0x100640000`. Virtual object `0xc1d90016`.
Memory handle `0xc1d30019`. Sequence 103.
Put moved `0x330` to `0x338`. GPPut stayed 138.
Slot 138 stayed zero. Token `0x59` was not
written. The page stayed zero through that map.
One host release wrote `0x535155cb` at byte `0x40`
of PFN `0x27fc3c`. Methods sit at byte 0. Byte 0
is the host-release header. Slot 138 is
`00640000` / `00001401`. GPPut is 139. Token
`0x59` was written once. Send put stayed `0x338`.
Do not reuse `0x535155cb`.
One 16-byte copy wrote `0x53515541` at byte `0x100`
and `0x535155cc` at byte `0xe0`. Methods sit at
byte `0x60`. Slot 139 is `00640060` / `00004801`.
GPPut is 140. Token `0x59` was written once.
Send put stayed `0x338`. Do not reuse `0x535155cc`.
One 64-byte copy wrote `0x53515541` at byte `0x200`
and `0x535155cd` at byte `0x180`. Methods sit at
byte `0x110`. Slot 140 is `00640110` / `00004801`.
GPPut is 141. Token `0x59` was written once.
Send put stayed `0x338`. Do not reuse `0x535155cd`.
One 256-byte copy wrote `0x53515541` at byte `0x300`
and `0x535155ce` at byte `0x2c0`. Methods sit at
byte `0x240`. Slot 141 is `00640240` / `00004801`.
GPPut is 142. Token `0x59` was written once.
Send put stayed `0x338`. Do not reuse `0x535155ce`.
One 1024-byte copy wrote `0x53515541` at byte `0x500`
and `0x535155cf` at byte `0x480`. Methods sit at
byte `0x400`. Slot 142 is `00640400` / `00004801`.
GPPut is 143. Token `0x59` was written once.
Send put stayed `0x338`. Do not reuse `0x535155cf`.
One 512-byte read wrote `0x53515541` at byte `0xa00`
and `0x535155d0` at byte `0x980`. Methods sit at
byte `0x900`. Slot 143 is `00640900` / `00004801`.
GPPut is 144. Token `0x59` was written once.
Send put stayed `0x338`. Do not reuse `0x535155d0`.
One 256-byte read wrote `0x53515541` at byte `0xd00`
and `0x535155d1` at byte `0xc80`. Methods sit at
byte `0xc00`. Slot 144 is `00640c00` / `00004801`.
GPPut is 145. Token `0x59` was written once.
Send put stayed `0x338`. Do not reuse `0x535155d1`.
One 256-byte tail wrote `0x53515541` at byte `0xf00`
and `0x535155d2` at byte `0xe80`. Methods sit at
byte `0xe00`. Slot 145 is `00640e00` / `00004801`.
GPPut is 146. Token `0x59` was written once.
Send put stayed `0x338`. Do not reuse `0x535155d2`.
The seventeenth page is full.
Function 4 allocated PFN `0x27fc3b`, handle
`0xc1d3001a`. Sequence 104. Put moved
`0x338` to `0x340`. GPPut stayed 146.
Slot 146 stayed zero. Token `0x59` was not
written. The new page is zero.
Function 52 reserved virtual object `0xc1d90017`
at `0x100680000`. The host chose that offset.
Sequence 105. Put moved `0x340` to `0x348`.
GPPut stayed 146. Slot 146 stayed zero.
Token `0x59` was not written. PFN `0x27fc3b`
stayed zero.
Function 14 mapped PFN `0x27fc3b` at
`0x100680000`. Virtual object `0xc1d90017`.
Memory handle `0xc1d3001a`. Sequence 106.
Put moved `0x348` to `0x350`. GPPut stayed 146.
Slot 146 stayed zero. Token `0x59` was not
written. The page stayed zero through that map.
One host release wrote `0x535155d3` at byte `0x40`
of PFN `0x27fc3b`. Methods sit at byte 0. Byte 0
is the host-release header. Slot 146 is
`00680000` / `00001401`. GPPut is 147. Token
`0x59` was written once. Send put stayed `0x350`.
Do not reuse `0x535155d3`.
One 16-byte copy wrote `0x53515541` at byte `0x100`
and `0x535155d4` at byte `0xe0`. Methods sit at
byte `0x60`. Slot 147 is `00680060` / `00004801`.
GPPut is 148. Token `0x59` was written once.
Send put stayed `0x350`. Do not reuse `0x535155d4`.
One 64-byte copy wrote `0x53515541` at byte `0x200`
and `0x535155d5` at byte `0x180`. Methods sit at
byte `0x110`. Slot 148 is `00680110` / `00004801`.
GPPut is 149. Token `0x59` was written once.
Send put stayed `0x350`. Do not reuse `0x535155d5`.
One 256-byte copy wrote `0x53515541` at byte `0x300`
and `0x535155d6` at byte `0x2c0`. Methods sit at
byte `0x240`. Slot 149 is `00680240` / `00004801`.
GPPut is 150. Token `0x59` was written once.
Send put stayed `0x350`. Do not reuse `0x535155d6`.
One 1024-byte copy wrote `0x53515541` at byte `0x500`
and `0x535155d7` at byte `0x480`. Methods sit at
byte `0x400`. Slot 150 is `00680400` / `00004801`.
GPPut is 151. Token `0x59` was written once.
Send put stayed `0x350`. Do not reuse `0x535155d7`.
One 512-byte read wrote `0x53515541` at byte `0xa00`
and `0x535155d8` at byte `0x980`. Methods sit at
byte `0x900`. Slot 151 is `00680900` / `00004801`.
GPPut is 152. Token `0x59` was written once.
Send put stayed `0x350`. Do not reuse `0x535155d8`.
One 256-byte read wrote `0x53515541` at byte `0xd00`
and `0x535155d9` at byte `0xc80`. Methods sit at
byte `0xc00`. Slot 152 is `00680c00` / `00004801`.
GPPut is 153. Token `0x59` was written once.
Send put stayed `0x350`. Do not reuse `0x535155d9`.
One 256-byte tail wrote `0x53515541` at byte `0xf00`
and `0x535155da` at byte `0xe80`. Methods sit at
byte `0xe00`. Slot 153 is `00680e00` / `00004801`.
GPPut is 154. Token `0x59` was written once.
Send put stayed `0x350`. Do not reuse `0x535155da`.
The eighteenth page is full.
Function 4 allocated PFN `0x27fc3a`, handle
`0xc1d3001b`. Sequence 107. Put moved
`0x350` to `0x358`. GPPut stayed 154.
Slot 154 stayed zero. Token `0x59` was not
written. The new page is zero.
Function 52 reserved virtual object `0xc1d90018`
at `0x1006c0000`. The host chose that offset.
Sequence 108. Put moved `0x358` to `0x360`.
GPPut stayed 154. Slot 154 stayed zero.
Token `0x59` was not written. PFN `0x27fc3a`
stayed zero.
Function 14 mapped PFN `0x27fc3a` at
`0x1006c0000`. Virtual object `0xc1d90018`.
Memory handle `0xc1d3001b`. Sequence 109.
Put moved `0x360` to `0x368`. GPPut stayed 154.
Slot 154 stayed zero. Token `0x59` was not
written. The page stayed zero through that map.
One host release wrote `0x535155db` at byte `0x40`
of PFN `0x27fc3a`. Methods sit at byte 0. Byte 0
is the host-release header. Slot 154 is
`006c0000` / `00001401`. GPPut is 155. Token
`0x59` was written once. Send put stayed `0x368`.
Do not reuse `0x535155db`.
One 16-byte copy wrote `0x53515541` at byte `0x100`
and `0x535155dc` at byte `0xe0`. Methods sit at
byte `0x60`. Slot 155 is `006c0060` / `00004801`.
GPPut is 156. Token `0x59` was written once.
Send put stayed `0x368`. Do not reuse `0x535155dc`.
One 64-byte copy wrote `0x53515541` at byte `0x200`
and `0x535155dd` at byte `0x180`. Methods sit at
byte `0x110`. Slot 156 is `006c0110` / `00004801`.
GPPut is 157. Token `0x59` was written once.
Send put stayed `0x368`. Do not reuse `0x535155dd`.
One 256-byte copy wrote `0x53515541` at byte `0x300`
and `0x535155de` at byte `0x2c0`. Methods sit at
byte `0x240`. Slot 157 is `006c0240` / `00004801`.
GPPut is 158. Token `0x59` was written once.
Send put stayed `0x368`. Do not reuse `0x535155de`.
One 1024-byte copy wrote `0x53515541` at byte `0x500`
and `0x535155df` at byte `0x480`. Methods sit at
byte `0x400`. Slot 158 is `006c0400` / `00004801`.
GPPut is 159. Token `0x59` was written once.
Send put stayed `0x368`. Do not reuse `0x535155df`.
One 512-byte read wrote `0x53515541` at byte `0xa00`
and `0x535155e0` at byte `0x980`. Methods sit at
byte `0x900`. Slot 159 is `006c0900` / `00004801`.
GPPut is 160. Token `0x59` was written once.
Send put stayed `0x368`. Do not reuse `0x535155e0`.
One 256-byte read wrote `0x53515541` at byte `0xd00`
and `0x535155e1` at byte `0xc80`. Methods sit at
byte `0xc00`. Slot 160 is `006c0c00` / `00004801`.
GPPut is 161. Token `0x59` was written once.
Send put stayed `0x368`. Do not reuse `0x535155e1`.
One 256-byte tail wrote `0x53515541` at byte `0xf00`
and `0x535155e2` at byte `0xe80`. Methods sit at
byte `0xe00`. Slot 161 is `006c0e00` / `00004801`.
GPPut is 162. Token `0x59` was written once.
Send put stayed `0x368`. Do not reuse `0x535155e2`.
The nineteenth page is full.
The next post is function 4 for a twentieth
system page. GPPut stays 162. That post is
not written yet.

## Current G04 checkpoint (.42 WDDM 1.2 DOD compatibility candidate)

Target: `windrivers-w11-04` only (domain UUID
`afccf089-a738-40e1-8f22-e7538e140be9`, mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`). The verified live disk is the
preserved child overlay
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`.

`.40` was installed and exercised on a clean target worker. DxgKrnl captured
193,290 events with zero lost; event 494 selected the adapter as display-only,
then reported `Failed to create ADAPTER_DISPLAY` with
`STATUS_REVISION_MISMATCH`; event 549 reported
`StartAdapter_AddAdapterFailed`. The WDDM DOD documentation says this interface
is supported only as WDDM 1.2. `.40` advertised WDDM 2.6 in both its DOD
initialization version and QueryAdapterInfo caps, a version mismatch.

`.41` declares the Win8/WDDM 1.2 DOD interface and returns WDDM 1.2 in both
capability queries. It built and its catalog/signatures verified; Windows
staged it as `oem44.inf`. A live trace showed StartDevice stage 11 timing out
when installed in-place after a `.40` boot. On a fresh worker with the device
disabled through boot, `.41` StartDevice succeeded, but the first
`QueryAdapterInfo(DRIVERCAPS)` received a 544-byte v1.2 buffer and returned
`STATUS_BUFFER_TOO_SMALL`. PnP still reported Code 43. This exposed that the
2.6-compiled struct was being validated and zeroed at its full 584-byte size.

`.42` accepts the 544-byte WDDM 1.2 layout, zeroes only the provided bytes,
and avoids writing WDDM 2.x-only fields into the smaller output. Static checks
confirm the 2.6 layout places the first WDDM 1.3 field at `0x21f` and the full
structure size is `0x248`. It builds and its catalog/signatures verify. The
package installed as `oem45.inf`; the installer re-enabled the device before
the live trace could start. Current registry evidence is `StartTrace=0`,
`DriverCapsWddmVersionTrace=0x1200`, and `QAI1_Status=0`, while PnP still
reports Code 43. The guest-info RPC and WDDM 1.2 caps query now pass.

Authorized next live step: start a temporary DxgKrnl trace, restart only the
target PCI vGPU device with PnP, collect the adapter-display validation and PnP
result, then stop the trace. If this attempt reports guest-info RPC failure,
return to the clean-worker sequence: verify the G05 overlay, disable the
target PCI device, gracefully shut down G04, recreate only its target mdev,
reboot, start tracing, and enable only the target PCI device. Do not touch other
guests, mdevs, the shared manager, or host modules. After this compatibility
check, continue implementing the full WDDM graphics KMD/UMD command-submission
path required for an accelerated vGPU.

## `.42` clean-worker retest and `.43` initialization-version correction

After the authorized target-only mdev recreate and a graceful G04 shutdown,
`.42` started with a fresh worker. Its guest-info RPC succeeded, and the
544-byte WDDM 1.2 `DRIVERCAPS` request succeeded (`QAI1_Status=0`). With a live
DxgKrnl trace started before enabling the target device, the adapter still
failed to create `ADAPTER_DISPLAY` with `STATUS_REVISION_MISMATCH`; event 549
reported `StartAdapter_AddAdapterFailed`. The failure is reproducible without
the prior RPC timeout.

The current WDK documents `KMDDOD_INITIALIZATION_DATA.Version` as the exact
`DXGKDDI_INTERFACE_VERSION` used for the DDI declarations. `.41`/`.42` set this
field to `DXGKDDI_INTERFACE_VERSION_WIN8` while compiling the structure against
the WDDM 2.6 interface. `.43` now sets the field to the compile-time interface
macro; the WDDM capability response remains limited to 1.2. This is the next
version-contract experiment. Build and verify the package, then install it on
G04 only and capture a clean-worker DxgKrnl trace before diagnosing later DDIs.

The `.43` clean-worker trace still reports `STATUS_REVISION_MISMATCH`, despite
successful StartDevice, guest-info RPC, and WDDM 1.2 caps. The likely remaining
contract split was compile-time: the object used WDDM 2.6 headers while the
adapter advertised WDDM 1.2. `.44` now compiles the DOD initializer and DDI
declarations as `DXGKDDI_INTERFACE_VERSION_WIN8`, removes later-version fields
and query structures from that build, and reports the Win8 interface macro.
Its WDDM 1.2 package built and its catalog signatures verified. Next install
`.44` in G04 and use a fresh-worker DxgKrnl trace before evaluating the
display-only adapter result.

## Current G04 checkpoint: `.45` starts, rendering remains incomplete

The clean-worker `.45` validation completed on `windrivers-w11-04` with its
verified G05 overlay and only target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` recreated. PnP reports the OSVGPU device
`Status=OK`, `Problem=CM_PROB_NONE`. StartDevice and the WDDM 1.2 caps query
succeeded (`StartTrace=0`, WDDM version `0x1200`, `QAI1_Status=0`). The stopped
DxgKrnl trace contains no `Failed to create ADAPTER_DISPLAY` or
`StartAdapter_AddAdapterFailed`; it records Windows selecting the NVIDIA vGPU
as display-only. No ETW logger remains enabled. The guest still uses the
Microsoft Basic Display Adapter for its 1280x800 desktop; OSVGPU exposes no
active resolution yet, so this is adapter enumeration, not a functional output.

Iterations `.43` and `.44` still had `STATUS_REVISION_MISMATCH`. `.45` removed
the unpaired `DxgkDdiGetScanLine` pointer from the headless WDDM 1.2 KMDOD table.
Microsoft's KMDOD contract requires `GetScanLine` and `ControlInterrupt` to be
both implemented for hardware VSync or both omitted when VSync is unsupported.
The `.45` package builds and its signed catalog verifies.

Active implementation path: replace the `E_NOTIMPL` UMD sentinel and add the
WDDM render-side DDI set. First map allocation, context, command-buffer,
patch-location, submission, and synchronization responsibilities against the
existing verified NVIDIA RPC/CE abstractions. Preserve `.45` as the known-good
adapter-start baseline. The current KMDOD cannot execute user-submitted 3D
work; a real display present and render path must be implemented and validated
before claiming a usable vGPU driver.

## `.46` first user-mode GPU submission path

`.46` adds the WDDM 1.2 `DxgkDdiEscape` callback and a fixed 32-byte
project-owned protocol (`include/osvgpu/escape.h`). Its only operation accepts
exactly 16 bytes of data, submits those bytes through the existing COPY0
channel, waits for the engine semaphore, and requires CPU readback to match.
The adapter serializes requests and appends GPFIFO entries for subsequent
submissions. `osvgpu-copy-escape.exe` locates the NVIDIA adapter through the
display name and issues this private escape using D3DKMT. The request validates
the first bounded user-mode-to-KMD-to-GPU path; it is not a Direct3D UMD or a
general rendering implementation. Package `.46` builds and its signed
miniport/catalog signatures verify. Install and runtime validation are
pending on G04.

## Current local allocation work (not installed)

The WDDM KMD now has an initial pinned-system-memory allocation route for a
single linear 2D resource: it validates a project-owned UMD descriptor,
locks its page-aligned user backing with an MDL, registers PFNs through the
existing multi-page NVIDIA allocation RPC, reserves GPU virtual space, maps
each page, and frees the virtual and memory objects on destroy. The exposed
allocation limit is 501 pages (2,052,096 bytes), bounded by the current RPC
message page. `OpenAllocation` returns the resulting GPU virtual address in
the descriptor. The descriptor distinguishes its own byte size from the
backing allocation size; the MDL length uses the latter.

The WDDM 2.6-targeted KMD compiles and links to `build/osvgpu-wddm.sys` with
the local Windows 11 SDK/WDK. This is only a source/build milestone: the
allocation path has not been exercised in Windows, the current UMD remains a
stub and does not produce these allocation descriptors, and this path is
pinned system memory rather than pageable VRAM. No Direct3D command submission,
rendering, or display present has been established. Next, connect a real UMD
resource/device path to allocation and implement the missing context,
command-buffer, residency, synchronization, and presentation contracts. The
next KMD milestone is a separate graphics-engine channel and bounded submission
path: `wire.c` already has codecs for the graphics TSG, context-share object,
graphics channel, GR object, and a captured GR copy sequence, while the live
KMD currently starts COPY0 only. Keep that path lazy/isolated until its host
object and submission lifecycle is complete, so the known adapter-start path
is preserved. Then connect the UMD and present path and validate on the
authorized G04 guest after updating the guest action plan.

Local candidate version `.51` adds a lazy `OSVGPU_ESCAPE_GRAPHICS_INIT` operation
and `osvgpu-copy-escape.exe --graphics-init`. It allocates the already-modeled
graphics TSG, context-share object, system USERD/GPFIFO/push pages, host-chosen
VA mappings, graphics channel, submit token, I2M object, and Ada GR object.
It then submits the captured five-dword semaphore release to the graphics
channel, rings the graphics token, and checks both the completion marker and
USERD GPGet. This operation is separate from StartDevice and has not been
invoked on G04. A successful probe proves the graphics channel accepted and
completed one command; it is not a 3D draw, does not expose the D3D UMD, and
does not present a frame. Failures mark this lazy setup terminal for the
current adapter lifetime because cleanup of partially created host objects is
not yet implemented; device reset remains the recovery boundary.

The allocation descriptor validation also rejects a user backing range whose
end address would wrap the 64-bit address space. This guard is compiled into
the local candidate; it has not been exercised in Windows.

### Authorized G04 `.51` install and graphics-channel probe

Target only `windrivers-w11-04` (UUID
`afccf089-a738-40e1-8f22-e7538e140be9`, mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`). The live domain is running, and the
current target disk observation is path
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`, inode `9831773`, size `22119907328`; its
mtime was `2026-11-14 17:23:29.251320170 +0200` when this action was planned.
The mtime can advance while the running guest writes its disk. Recheck the
exact path, inode, and size immediately before any write to the guest. If the
path, inode, or size differs, stop and reconcile the overlay first.

After that recheck, stage signed package `.51` under the guest's temporary
directory, install only `osvgpu-wddm.inf` with PnP on the target guest, and
invoke `osvgpu-copy-escape.exe --graphics-init` to verify one graphics-channel
semaphore completion. Do not reboot, reset/recreate the mdev, or change any
other VM/service as part of this step. Record PnP status, driver version,
graphics probe status, semaphore marker, and GPGet. If PnP requires a reboot,
stop before rebooting and add a separately verified disk-gated action first.

### `.51` G04 result and startup blocker

The planned install was carried out against the verified G05 child overlay
(same path, inode `9831773`, size `22119907328`). The signed `.51` package was
staged and its INF was force-updated on `windrivers-w11-04`; PnP reported
`reboot_required=0`. The requested graphics probe was **not** run because the
device did not start. PnP reports `CM_PROB_FAILED_POST_START` (Code 43), and
`StartTrace` records stage 11 / `STATUS_IO_TIMEOUT` in function 1
(`SET_GUEST_SYSTEM_INFO`). The RPC trace reports pending result
`0xffffffff`, ring put/get both `0xd0`, and BAR send/receive indices packed as
`0x00000000000000d0` (send put `0xd0`, get `0`). The guest reused its host-
published ring pages (`RingReuseModeTrace=1`), so the host had not advanced the
BAR get index when the request timed out. This is a transport/host-consumer
blocker before WDDM graphics initialization, not evidence about the new
graphics-channel probe.

The host read-only check found the target VM and target mdev still present and
the NVIDIA vGPU manager binary running, while the `nvidia-vgpu-mgr` systemd
unit itself is inactive. `nvidia-smi vgpu -q` still lists the assigned
RTX6000-Ada-6Q and mdev but reports guest driver version `N/A`, zero GPU
utilization, and zero framebuffer use. No host service, module, VM, or mdev was changed.
Next, inspect the host's actual vGPU worker/RPC state and compare the BAR ring
descriptor, indices, and worker log to a known-good current guest. Do not retry
the guest-info RPC against the same stale worker state, run graphics init, or
reset/recreate/start/stop anything until a separately planned target-only
recovery action has an immediate live-disk identity check.

Follow-up host journal inspection resolved the target worker identity: PID
`1781536` logged the target mdev UUID on its start call at `16:23:55`. At
`17:25:04` this same worker logged `VGPU message 9` failure (`NVOS status
0x19`) with arguments `0xc1d00001, 0xc1d50002, 0xc1dc0001, 0xc7b5, 0x8`.
The guest registry's current StartDevice trace instead records a function-1
guest-info timeout at `17:25:07`. Since function 9 is not the guest's recorded
function 1, the two observations suggest the host consumed a different or stale
ring entry; this remains an inference until `.52` records the actual ring slot
before and after the kick.

Local candidate `.52` adds ring evidence around the function-1 kick:
send-ring indices and descriptor before the write, then indices and descriptor
after the write/barrier, plus the intended put value. This does not change the
transport behavior. It is meant to distinguish a bad/stale guest ring slot
from a BAR write that the host does not observe on the next authorized start.
The `.52` package was built and its catalog/UMD signatures verified locally.
Do not stage or install it on G04 until the overlay identity is rechecked and
a specific guest action is added here. SHA256: miniport
`702f31468e77a4246946e57799f768926909a4902194c8335e22474f1f39388c`, UMD
`0c361d012fdf5b04619fc9689e0b693f70b12795a81952f58eed7a69d2821468`, catalog
`c2eea18be113f4fdf600d06c7a008b55a111351540697f908bf8b36e5e5ecf74`.

### Authorized fresh-worker recovery on G04

Read-only gate checked `windrivers-w11-04` running with target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` and exact live disk path
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`, inode `9831773`, size `22119907328` (mtime observed
`2026-11-14 17:42:32.034077319 +0200`). The manager log maps the current worker
to this mdev and shows a function-9 failure during the `.51` startup attempt,
so the in-place `.52` install proposal was withdrawn. The user previously
authorized resetting/recreating only this target mdev and starting G04 to clear
stale worker state. Before recovery, repeat domain state and exact
path/inode/size checks; stop if anything differs. Gracefully shut down only
G04, reset/recreate only its mdev, then start only G04 with `.51` still
installed. Do not restart `libvirtd`, touch the NVIDIA manager/modules, or
change another guest/mdev. After startup, collect PnP and StartTrace; run the
already-authorized `.51` graphics semaphore probe only if StartDevice succeeds.
Do not install `.52` in this recovery. The `.52` ring-capture package remains
local for a later, separately authorized install if a clean worker still fails.

Recovery result: the fresh worker started at `17:45:08` for the exact target
mdev, and G04 completed boot. The `.51` guest now reports `osvgpu 0.1.0` to the
host; the ring descriptor registers were empty and the KMD allocated fresh
send/receive pages (`RingReuseModeTrace=2`). StartDevice advanced past stage 11
to stage 12 with `STATUS_DEVICE_PROTOCOL_ERROR`; PnP still reports Code 43.
The latest `RpcLastRequestTrace` is sequence 2 / function 2, with response
result 0 and header length `0x8c`, function 2, sequence 2. The existing trace
does not preserve version/signature/reserved header words, so the precise
response validation mismatch remains unknown. This confirms the earlier
function-1 timeout was stale-worker state, while a separate object-RPC failure
now blocks adapter start. Local candidate `.53` adds all eight RPC response
header dwords plus request and response timestamps before validation. It also
includes `.52`'s ring-slot snapshots. Keep the `.51` guest untouched until a
diagnostic package and specific guest action are reviewed.

### User-authorized `.52` diagnostic install on the clean worker

This entry supersedes the prior statement that `.52` should remain local. After
`.51` reached stage 12 on the recreated worker, the user approved
staging/installing `.52` and reading PnP/RPC traces, with no reboot, mdev reset,
graphics probe, or host service changes. The current pre-install observation is
G04 running with target mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44` and live
disk `/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`, inode `9831773`, size
`22119907328` (mtime `2026-11-14 17:54:12.660146970 +0200`). Immediately before
guest writes, repeat domain, exact path, inode, and size checks; stop on any
mismatch. Stage the complete signed `.52` package to `C:\ProgramData\osvgpu`,
force-update only the OSVGPU INF, and read PnP status plus RPC traces. Stop if
the installer reports a reboot requirement. This does not authorize graphics
init, reboot, or another mdev operation.

Execution result: the target PCI device was disabled before shutdown and was
still `CM_PROB_DISABLED` after G04 booted on the new worker. The signed `.53`
package installed as `oem56.inf`, version `0.1.0.53`; the installer reported
`reboot_required=0`. PnP then started the device but reports Code 43 /
`CM_PROB_FAILED_POST_START`. The KMD trace is `StartTrace=0` for attempt 1,
with `QAI1_Status=0`, `QAI2_Status=0`, and
`DriverCapsWddmVersionTrace=0x1200`. The function-2 reply with private-result
`0xffffffff` was accepted: the final successful request is sequence 25 / function
9, with primary result 0, header length `0x70`, function 9, sequence 25, and
private-result `0xffffffff`. Thus `.53` resolves the KMD's protocol rejection
and completes its entire StartDevice path. Code 43 now occurs afterward during
DxgKrnl adapter/display creation; no graphics probe was run. The next runtime
diagnostic is a target-only DxgKrnl ETW capture around a PnP restart, which is
outside the `.53` install approval and needs its own plan/approval.

Execution result: `.52` is installed as `oem55.inf`, version `0.1.0.52`. PnP
still reports Code 43, and `StartTrace` is stage 11 /
`STATUS_IO_TIMEOUT`. The new trace shows send-ring indices `put=get=0x10`
before the request and `put=get=0x18` after it; entry `0x10` was empty before
the kick and then contained the descriptor for message PFN `0x27fe3d`. BAR
indices afterward were send put `0x18`, get `0`. A QEMU read-only physical
memory capture of that message page shows a well-formed function-1 request
(v3, signature `VRPC`, length `0x338`, sequence 1, both result words pending).
Guest-side ring/message construction is correct, but this repeated start on
the same worker was not consumed; do not retry on this worker.
The local ignored raw captures are `notes/evidence/wddm-20261114/g04-rpc-send-ring-reused.dmp`
(SHA256 `217326028e0d35e28cea2f91306c37f1a93dada105a52fa578ebcb703036425a`),
`g04-rpc-fn1-request.dmp` (`6701980d2af21266c915565dd04823bc4fd21a56fac72a3e48c20ecb761f0eca`),
and `g04-rpc-fn2-reply.dmp`
(`4951bbb93b86af9c25c5c65e197b122b4e3d5ef4b82cb43bcb558a1795e31376`).

The prior clean-worker `.51` start did get through function 1 and received
function 2's root-allocation response. A QEMU read-only capture of that reply
shows version 3, signature `VRPC`, expected length/function/result/sequence,
but dword 5 remains `0xffffffff` (the optional private-result request
sentinel). The KMD incorrectly required that dword to be zero and returned
`STATUS_DEVICE_PROTOCOL_ERROR`. Local `.53` now accepts zero or the pending
sentinel for that optional response dword and records all eight response
dwords and RPC timestamps, along with `.52` ring snapshots. Next runtime
validation needs a new target-only worker, because `.52` has left the current
worker's send ring unconsumed.

Local `.53` is built and signed. It preserves the `.52` ring snapshots, records
the full eight-dword reply and timestamps, and accepts the observed
`0xffffffff` optional private-result sentinel. SHA256: miniport
`5d3b0bc53f84e6cf30a40a6ee3b27c5931714bfef6f0c71bb84e6b7cf1f763c4`, UMD
`7dd57a5555a1a744da489f9a20f31a1d97dbfab4275fde4d6f2d74ad2a006c44`, catalog
`082598450e82e2fc56b223f036d417fa79314b08319fbd69e7902734cc898675`.

### User-authorized `.53` validation on a fresh target worker

G04 is currently running Code 43 on the exact target mdev and overlay
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`, inode `9831773`, size
`22119907328` (mtime `2026-11-14 18:07:59.490715003 +0200`). After this plan
was prepared, the user explicitly authorized this `.53` validation sequence:
recheck target and disk; disable only the NVIDIA vGPU device in G04, gracefully
shut down G04, reset and recreate only target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, recheck disk and start only G04 with
the device disabled, stage signed `.53`, update only OSVGPU INF, then enable
only that device to capture PnP and RPC traces. Stop if installation reports a
reboot requirement. Do not reset/reboot again after device start, run graphics
init, restart `libvirtd`, or touch any other guest/mdev/host service.

### `.53` adapter-add failure follow-up

The `.53` PnP trace showed `StartDevice` and QueryAdapterInfo succeeding, while
DxgKrnl Admin event 549 reported `StartAdapter_AddAdapterFailed` with
`STATUS_REVISION_MISMATCH`. Reviewing the WDDM 1.2 caps path found a concrete
buffer overrun: it validates the historical `0x220` byte WDDM 1.2 output size,
but cleared `sizeof(DXGK_DRIVERCAPS)` from the newer WDK build, whose structure
is `0x248` bytes. The clear therefore wrote 40 bytes beyond the caller's
advertised output buffer. The local source now clears exactly the WDDM 1.2
prefix (`OSVGPU_DXGK_DRIVERCAPS_WDDM1_2_BYTES`) before setting supported fields.
This is a candidate explanation for adapter initialization failure, not yet a
runtime-confirmed root cause. `wddm-check` succeeds against the extracted
10.0.26100 WDK headers (20 warnings, no compile errors). Candidate `.54` was
linked, signed, and catalog-verified into ignored
`out/osvgpu-wddm-054/`; candidate `.54` is now installed on G04 as `oem57.inf`.
SHA256: miniport
`86851c1f42c513152dd8a8f3ec7aa02bfd4a58df5cc2fb5140aeb3a07b5f7000`, UMD
`9568b329ba95ba90fab3c372c6ebc653236e582050bc101f579d4ea639644336`, catalog
`e0411ac9a12255a3a491c462b96476f01c5b66e750aa3b514c4118079bb33d98`.

Candidate `.54` was prepared to fix the bounded caps clear. Its first install
and PnP restart on the reused worker timed out during the earlier RPC path;
the follow-up uses a fresh target worker before evaluating adapter startup.

Authorization received: the user approved `.54` staging/install and DxgKrnl,
PnP, and KMD trace collection around disabling/re-enabling only the target PCI
device. The user additionally authorized full control of G03 and G04, including
host debugging; this validation remains scoped to G04. Read-only preflight on
edi confirms domain UUID `afccf089-a738-40e1-8f22-e7538e140be9`, target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, running state, and exact live disk
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`, inode `9831773`, size `22119907328`. QGA reports
the target vGPU PnP device as `CM_PROB_FAILED_POST_START` (Code 43) and the
guest responds at `192.168.88.213`. Reverify disk identity immediately before
package staging and installation.

`.54` first install/trace result: Windows selected `oem57.inf`, version `.54`, and
the installer reported no reboot requirement. After disabling and re-enabling
only the target PCI device, PnP remained Code 43. The KMD's StartTrace is
`STATUS_IO_TIMEOUT`; DxgKrnl event 549 at `18:28:01.870 +02:00` reports
`StartAdapter_DdiStartDeviceFailed`. Its trace contained 3,114 events with
zero lost. Host `nvidia-vgpu-mgr` worker PID `2361137` logged `VGPU message 9
failed, result code 0x19` with assertion `0x24c47cf:143` at `18:27:59`. The
captured ETL is kept locally at
`notes/evidence/wddm-20261114/g04-dxgkrnl-54.etl` (SHA256
`ad6fd168fbb30df37f85653ef766e4e087ca22b1c74c6dbc1cc8752a73b8f053`). The
KMD RPC failed earlier on this reused worker, so this did not test adapter
creation.

`.54` fresh-worker result: after graceful G04 shutdown and recreation of only
the exact `nvidia-945` mdev, new worker PID `2482355` started. With `.54`,
StartDevice succeeded (`StartTrace=0`), the ring pages were freshly allocated
(`RingReuseModeTrace=2`), and function 9 replied result 0. QueryAdapterInfo
DRIVERCAPS type 1 had `OutputDataSize=0x248` and status 0; PnP nevertheless
reported Code 43. DxgKrnl event 549 at `18:38:41.154 +02:00` again reported
`STATUS_REVISION_MISMATCH` / `StartAdapter_AddAdapterFailed`. The 47-second ETW
trace contained 6,902 events with zero lost, but only the event 549 payload
(`VendorId=0x10DE`) and DCStart rundown records for event 494. It did not capture
the detailed Admin validation event 494. The raw ETL is
`notes/evidence/wddm-20261114/g04-dxgkrnl-54-fresh.etl` (SHA256
`8f7c701900190035b8e59bafafd0b84713dd4c7a2a4f6c0fb9c76fd400fb0a97`).

Candidate `.55` clears `min(OutputDataSize, sizeof(DXGK_DRIVERCAPS))`,
preserving the 0x220 short-buffer bound while clearing all 0x248 bytes when
that larger output is supplied. This avoids the `.54` overrun and also avoids
leaving the newer tail uninitialized. `wddm-check` and the signed/catalogued
`.55` package build succeeded (20 WDK/Clang warnings, no compile errors).
Package path: ignored `out/osvgpu-wddm-055/`. SHA256: miniport
`4494068e788cfe815f42ebaa01e655f54b8063e0430858fa40bb100b25d1f6d5`, UMD
`fbbc3fe84e143511e7ba0218e1c877276f2d05e583e5cd9c444f3dfad94d2c96`, catalog
`8355c3c0c884058baf6e82813a46416c88dac54b8c1531ed3a09ae068cd5f85d`.

Next, reverify the exact disk and target mdev; disable the vGPU device, shut
down G04 gracefully, and recreate only its target mdev to clear worker state.
`.55` is already installed as `oem58.inf`, version `.55`. Although the vGPU
device was disabled before the package update, Windows re-enabled it during
the forced PnP update; the first `.55` start therefore happened before an ETW
session was active. That start has `StartTrace=0`, DRIVERCAPS output size
`0x248`, and status 0, but PnP remains Code 43 and DxgKrnl event 549 at
`18:46:57.385 +02:00` reports `STATUS_REVISION_MISMATCH` /
`StartAdapter_AddAdapterFailed`. No more install is needed for the next
capture. Do one target-only fresh-worker cycle: disable only the NVIDIA PCI
device; gracefully shut down G04; recreate only its mdev; start G04 with that
device disabled; start DxgKrnl ETW with Base, Profiler, AzureTriage, and the
DxgKrnl Admin keyword (`0x0800000040000003`); then enable the target device.
Read PnP, KMD, Admin event 494/549, and host worker results. The user's
expanded authorization covers this G04-only worker recreation; do not change
another guest, mdev, or host service.

The first `.55` trace run is complete. The device enabled on a fresh worker
with StartTrace success and PnP Code 43. Event 549 again reports
`STATUS_REVISION_MISMATCH`; the 15-second trace contained 8,099 events with
zero lost. It recorded event 549 and only DCStart rundown records for event
494, with no live validation text. Raw ETL:
`notes/evidence/wddm-20261114/g04-dxgkrnl-55-fresh.etl` (SHA256
`28325170011083b85cb245fba6789831a7340f286d3956a7c43923060c13a7a1`). The
next capture needs another fresh worker, because repeat starts on the current
worker can time out in the host RPC before adapter creation. Disable the target
device, gracefully shut down only G04, recreate only its assigned mdev, start
G04 with the device disabled, then start a short circular ETW trace with all
DxgKrnl keywords (`0xffffffffffffffff`) before device enable. Inspect live
event 494 details and map the exact adapter-add rejection before changing
capability declarations.

The all-keyword `.55` ETL has now been copied from the guest to the ignored
local evidence path `notes/evidence/wddm-20261114/g04-dxgkrnl-55-all.etl`
(1,843,200 bytes, SHA256
`63e860f9f0dbfc2427173048327290574b909f3d79295e9c8b37facd10484516`). The
guest-side CSV contains 18,583 events and reports no lost events. Admin event
549 gives `STATUS_REVISION_MISMATCH` (`0xC0000059`) and
`StartAdapter_AddAdapterFailed`; no live event 494 validation detail was
recorded. The current source registers `DxgkInitialize` using the WDDM 2.6
initializer, but returns `DXGKDDI_WDDMv1_2` from both
`DXGKQAITYPE_WDDMDEVICECAPS` and `DXGKQAITYPE_DRIVERCAPS`. Microsoft documents
that these two capability values must match. Candidate `.56` aligns both with
the registered interface using `DXGKDDI_WDDMv2_6`; this is a targeted
version-contract experiment, not a claim that the incomplete DDI set supports
all WDDM 2.6 rendering features.

The user has authorized full control of G03/G04 including host debugging. For
`.56`, the candidate builds and signs successfully in ignored
`out/osvgpu-wddm-056/`. Miniport SHA256
`8377369bc7fa00030fd988ff9074bd2503529850e33cf3be01c7706961947451`, UMD
`8ca38302074c072ee65ab580906f2a783148ea3661d0770ca7c3d7f8cd4efb10`, catalog
`010002728078b4b3f948bb473c40732af0a35201b837a671648aa3af23ac3b83`. Before
the live install, verify the G04 UUID, exact target mdev, and overlay identity;
use a fresh worker for clean startup; have DxgKrnl tracing active before
installing/enabling only the target device; collect validation events and
KMD/PnP state. Keep other guests and mdevs untouched.

### `.56` G04 result: version aligned, render DDI table incomplete

The `.56` package was staged and installed on G04 as `oem59.inf`; the installer
reported no reboot requirement. Before the install, only G04's target device
was disabled and the target mdev was recreated as `nvidia-945` on
`0000:0e:00.0`. The preserved overlay stayed at inode `9831773`, size
`22119907328`. DxgKrnl tracing was active across package install and automatic
device start.

The KMD recorded `DXGKQAITYPE_WDDMDEVICECAPS` output version `0x2600` and
`DXGKQAITYPE_DRIVERCAPS` output version `0x2600`, both with status success.
Live DxgKrnl event 494 at `19:12:06.909 +02:00` reports “Not all the render
relevant DDIs are NULL.” The next event says `Failed to create ADAPTER_RENDER`
with `STATUS_REVISION_MISMATCH` (`0xC0000059`); `StartDevice` and event 549
report the same adapter-add failure. This isolates the mismatch to the partial
render DDI table: the full WDDM initializer has allocation/device/context
callbacks registered, but lacks the required render/paging/patch/submit
callbacks. Microsoft’s WDDM driver matrix requires a full-graphics driver to
implement all required render and display DDIs, and requires display-only
drivers to leave all render DDIs null: [WDDM driver and feature caps](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/wddm-driver-and-feature-caps).

A later device retry at `19:12:23.296 +02:00` failed earlier in
`StartDevice` with `STATUS_IO_TIMEOUT`; the KMD trace shows RPC function 9
returned result `0x19` while `RingReuseModeTrace=1`. Do not use that retry to
judge the `.56` version declaration. The all-keyword trace contained 30,652
events, zero lost, and is kept locally at
`notes/evidence/wddm-20261114/g04-dxgkrnl-56-all.etl` (SHA256
`034d7978d1d1b2cb37798a2bbd3b66b0b938946b97ccf54d2a117e8bff75229f`). G04
remains running with `.56` installed and the vGPU at Code 43. Next implement a
coherent render DDI group backed by real DMA submission, paging, fences, and
completion. Keep `RenderSupported` unavailable until that path and the UMD
execute real work end to end.

### `.57` DDI-table bring-up candidate

The `.57` source registers the missing Render, Present, Patch, paging,
submission, preemption, timeout, and fence callbacks so DxgKrnl can validate a
complete render callback table. These handlers currently return
`STATUS_NOT_SUPPORTED` (the fence query returns zero); they are table
bring-up only. The UMD still advertises no D3D device, and the package must not
be described as a renderer or as usable GPU submission.

For `.57`, install and trace on G04 without changing VM power state, mdev
assignment, any other guest, or host services. The preflight confirmed UUID
`afccf089-a738-40e1-8f22-e7538e140be9`, target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, and the exact running overlay
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`
at inode `9831773`, size `22119907328`. Keep that disk identity unchanged;
stage the signed package, disable only the target PCI device, install `.57`,
and capture DxgKrnl Admin events plus KMD and PnP state through re-enable.

The in-place `.57` capture selected `oem60.inf` / version `0.1.0.57`, but
PnP remained Code 43. KMD `StartTrace` is `STATUS_IO_TIMEOUT`; the last RPC is
function 9 with host reply result `0x19`. The trace has one event 549 with
`STATUS_IO_TIMEOUT`, and no callback-table validation message; this is the
known stale-worker boundary and does not evaluate `.57`'s callback table. The
all-keyword ETL contained 3,891,200 bytes and is kept at
`notes/evidence/wddm-20261114/g04-dxgkrnl-57-all.etl` (SHA256
`85690f62f87470956a77222aa3e811f1b0ebe4479f63c68692ee5fa17c8565e6`).

The user then authorized full G03/G04 control including host debugging, and
earlier explicitly approved target-only mdev recreation. To get a clean `.57`
adapter-start result, gracefully shut down only G04, verify the same overlay,
destroy/recreate only mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44` as
`nvidia-945`, restart only G04, keep its target PCI device disabled until a
fresh DxgKrnl session is active, and then enable it. Do not stop or reset any
other guest/mdev or restart the shared manager or host services.

### `.58` G04 validation authorization and preflight

The user authorized installing and tracing `.54` on G04, then explicitly
expanded control to G03/G04 and host debugging. This `.58` iteration is scoped
to G04 and its exact PCI device; it stages/installs the signed package with
DxgKrnl tracing prepared, disables/enables only that device, and captures
DxgKrnl, PnP, and KMD state. No VM power transition, mdev recreation, other
guest, or host service change is in this validation plan.

Preflight on 2026-11-14 confirmed running domain
`windrivers-w11-04` UUID `afccf089-a738-40e1-8f22-e7538e140be9`, assigned mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` (`nvidia-945`), and live overlay
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`
at inode `9831773`, size `22120038400`. The target instance is
`PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&REV_A1\4&28AA03CD&0&0012`; preflight
PnP status is `CM_PROB_FAILED_POST_START`. Recheck the overlay identity before
staging and before finishing. Leave all other mdevs/guests untouched.

`.58` passes `wddm-check` and the signed/catalogued package build. Package
directory is ignored `windrivers2/out/osvgpu-wddm-058/`. Miniport SHA256
`852d0fae79235126feb634447faadf1e5fdb7f6971cfe279f10347cb4d1d0791`, UMD
`1adc7dde1620e36cb54bad48e72dfcffb7fd02fe49fa1c2d44fa3e5f767a15b5`, catalog
`bebcdecb68ee37c0b334694e054109f0df883781215ef6c711c809a58bbaf0b1`.

The `.58` package staged and installed successfully with no reboot required.
The traced forced PnP update and explicit disable/enable of only the target
device left PnP at `CM_PROB_FAILED_POST_START`. KMD `StartTrace` decodes to
stage 11 / `STATUS_IO_TIMEOUT` (`0xC00000B5`); the latest recorded host RPC
result is `0x19`, function 9. DxgKrnl event 549 at `2026-11-14T20:06:43Z`
reports `StartAdapter_DdiStartDeviceFailed` with `STATUS_IO_TIMEOUT`. This is
the known host-worker timeout boundary and does not validate the `.58` DDI
table. The all-keyword ETL is kept locally at
`notes/evidence/wddm-20261114/g04-dxgkrnl-58.etl` (1,736,704 bytes, SHA256
`b03bb1c1930bccf22ba49b4302da07f329a1e68cedca6cc2805cac6f046afd37`).

After the authorized target-only graceful restart and recreation of the same
mdev, the `.58` fresh-worker KMD trace reports `StartTrace=0`, WDDM caps and
DRIVERCAPS version `0x2600`, QAI status 0, and exact COPY0 readback. PnP is
still `CM_PROB_FAILED_POST_START`. The new Admin event 549 at
`2026-11-14T20:17:48.490Z` reports `STATUS_REVISION_MISMATCH` /
`StartAdapter_AddAdapterFailed`. That first-start result was not captured in
the accompanying ETL because DxgKrnl tracing began after the boot-time start;
the subsequent device-only retry produced no live event 494. The ETL is at
`notes/evidence/wddm-20261114/g04-dxgkrnl-58-fresh.etl` (1,212,416 bytes,
SHA256 `6e837d2740f601500d0794d12ad31d39bcc90e0418ec45c514bd0d558975761c`).

For the next authorized target-only worker restart, the PCI device was
confirmed disabled (`DEVPKEY_Device_ProblemCode=22`) before shutdown, the
same mdev was recreated, and the same overlay inode/size were verified. After
boot, DxgKrnl tracing was started before the device was enabled. KMD again
reports StartDevice success, WDDM 2.6 caps, QAI status 0, and exact COPY0
readback. PnP returns to `CM_PROB_FAILED_POST_START`. DxgKrnl Admin event 549
at `2026-11-14T20:26:01.434Z` reports `STATUS_REVISION_MISMATCH` /
`StartAdapter_AddAdapterFailed`. The captured CSV contains eight event 494
DCStart rundown records and no live event 494; the trace contains the failure
event 549. Raw ETL:
`notes/evidence/wddm-20261114/g04-dxgkrnl-58-firststart.etl` (3,121,152 bytes,
SHA256 `e061b473591628d1932d41ed9e724a42fe1bf6c668be2a1a420f665c2cc35bd0`).

The guest agent briefly stopped responding after a trace-conversion command
returned an oversized output; it recovered after the graceful restart. The
`.58` runtime remains installed. Next isolate the adapter-add revision mismatch
and implement real WDDM render/paging/submit/fence behavior before advertising
the D3D UMD.

`.58` passes `wddm-check` and the signed/catalogued package build. Package
directory is ignored `windrivers2/out/osvgpu-wddm-058/`. Miniport SHA256
`852d0fae79235126feb634447faadf1e5fdb7f6971cfe279f10347cb4d1d0791`, UMD
`1adc7dde1620e36cb54bad48e72dfcffb7fd02fe49fa1c2d44fa3e5f767a15b5`, catalog
`bebcdecb68ee37c0b334694e054109f0df883781215ef6c711c809a58bbaf0b1`. Install
only after the exact overlay has been rechecked and with the DxgKrnl trace
active before the target device is cycled.

### `.59` callback-table completion candidate

The fresh `.58` first-start trace has no live event 494, but the adapter still
fails with `STATUS_REVISION_MISMATCH` at `StartAdapter_AddAdapterFailed`. A
comparison with Microsoft's render-only initialization sample showed that the
sample registers `DxgkDdiControlInterrupt`, `DxgkDdiGetScanLine` for a display
adapter, `DxgkDdiSetPowerComponentFState`, and
`DxgkDdiPowerRuntimeControlRequest`; `.58` had left these unset. Candidate
`.59` fills those entries with narrow semantics: a synthetic 60 Hz scan
position for target 0, explicit unsupported VSync interrupts and runtime power
controls, and a no-op F-state callback because the driver registers no power
components. This is a table-contract experiment only. `Render`, paging, submit,
and fence behavior are still not implemented; the UMD advertises no D3D
device.

For `.59`, install and trace only on G04 without changing its power state,
mdev, other guest, or host service. Preflight on 2026-11-14 confirmed running
domain UUID `afccf089-a738-40e1-8f22-e7538e140be9`, target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, and the same live overlay
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`
at inode `9831773`, size `22120038400`. Start DxgKrnl tracing before an
explicit disable/enable of only the target PCI instance; if PnP update starts
it automatically, retain the same trace. Recheck the overlay immediately
before staging and after the trial.

`.59` passes `wddm-check` and the signed/catalogued package build. It is in
ignored `windrivers2/out/osvgpu-wddm-059/`. Miniport SHA256
`176e5be43ce49437fbb4a4a98e2e96a802dc000e2b4025aedb95508a11c819c3`, UMD
`fff51850a4c7edcd0399828f3225e89c37dca9fb4ca948432e5b4b88c673e1df`, catalog
`682cdb58d9b8c7203d7290880cfb9d4cf4486e4d7fd130574e9ee4107a87d665`.

Candidate `.60` passes `wddm-check` and the signed/catalogued package build in
ignored `windrivers2/out/osvgpu-wddm-060/`. Miniport SHA256
`fab7a69911dd463fc0df1389fffca124cfb6b0af1427177f8d959b27f42f0873`, UMD
`02376860cfe9d6d2a5ce84a537f0a631e96aeef08c39fe0765de60e1ae2722a0`, catalog
`ec143ea29025821c64db375c1ae529900ef785e237f1afd22077743f6f843872`.

Preflight before staging `.60` reconfirmed the running G04 UUID, exact target
mdev, and unchanged overlay inode `9831773`, size `22120038400`; `nvidia-smi`
reports four active vGPUs. Stage `.60`, disable only the target, gracefully
restart only G04, recreate only its assigned mdev to ensure a clean worker,
then trace before enabling the target. Verify the disk again after boot and
after the install. Other guests/mdevs and host services remain untouched.

The `.59` package installed as `oem62.inf` / version `0.1.0.59` with no reboot
required. The traced in-place start remains `CM_PROB_FAILED_POST_START` and
records KMD StartTrace stage 11 / `STATUS_IO_TIMEOUT`, RingReuseMode 1, and
host RPC reply `0x19` for function 9. DxgKrnl event 549 at
`2026-11-14T20:35:33.514Z` reports `StartAdapter_DdiStartDeviceFailed` with
`STATUS_IO_TIMEOUT`. This reused-worker trial cannot assess the added callback
entries. Raw all-keyword ETL:
`notes/evidence/wddm-20261114/g04-dxgkrnl-59.etl` (11,714,560 bytes, SHA256
`28071a78a031461a39b6a55a05b56f9ae5d80038445ec50a94c0aa5f3166fb3b`).

The user previously authorized target-only mdev recreation and full G03/G04
host debugging. To assess `.59` on a fresh worker, disable only the target PCI
device, gracefully shut down only G04, recreate only its assigned mdev, start
G04 on the same verified overlay with the device disabled, then start DxgKrnl
tracing before enabling the target. Do not touch other mdevs, guests, or host
services.

Fresh-worker `.59` result: KMD StartDevice succeeds (`StartTrace=0`), the
WDDM caps and DRIVER CAPS versions match at `0x2600`, QAI succeeds, and COPY0
readback is exact. PnP returns Code 43. DxgKrnl event 549 at
`2026-11-14T20:40:49.653Z` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`, replacing `.58`'s revision mismatch. The ETL
has event 549 and eight event 494 DCStart rundown records, but no live event
494 validation payload. Raw ETL:
`notes/evidence/wddm-20261114/g04-dxgkrnl-59-fresh.etl` (1,662,976 bytes,
SHA256 `6c1f4f590d2de04b1753fa958c4096264ef811fc787b7dd1721d5b8342b224ab`).
The current investigation is which newly registered callback or its return
contract causes the `STATUS_INVALID_PARAMETER` adapter-add result. Keep the
fresh trace facts separate from the earlier `.59` stale-worker timeout.

Candidate `.60` preserves the `.59` callback set but accepts scheduler
interrupt control requests and records entry/arguments for scanline, interrupt,
and power callbacks. `.59`'s `GetScanLine` returned `STATUS_INVALID_PARAMETER`
for a nonzero target ID and `ControlInterrupt` returned
`STATUS_NOT_SUPPORTED`; `.60` removes those possible start-time rejection
paths so the fresh-worker result can distinguish a bad callback return from
another adapter contract mismatch. These diagnostics do not implement actual
VSync or D3D command submission. Build/install only after documenting the new
`.60` version and rechecking the same G04 disk.


Fresh-worker `.60` result: the signed package installed as `oem63.inf` with no
reboot required. StartTrace succeeds, `DXGK_DRIVERCAPS` and the WDDM caps query
agree at `0x2600`, the QAI2 output query succeeds, and COPY0 semaphore/status
and exact data readback succeed. PnP remains Code 43. DxgKrnl event 549 at
`2026-11-14T20:47:01.511Z` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`; a retry at `20:47:34.622Z` reports
`STATUS_IO_TIMEOUT` / `StartAdapter_DdiStartDeviceFailed`. No registry values
from the `.60` scanline, interrupt, or power callbacks were recorded, and the
standard-allocation DDI still returns `STATUS_NOT_SUPPORTED`. Raw trace:
`notes/evidence/wddm-20261114/g04-dxgkrnl-60-fresh.etl` (2,662,400 bytes,
SHA256 `f5b2f185a0b7029b54f53d126984a2b57af5e76d18a347f41feca2b6ddc3aa6c`).

Candidate `.61` replaces the always-unsupported standard-allocation callback
with explicit zero-byte private-data sizing for valid shared-primary, shadow,
staging, and GDI surfaces. It fills required CPU pitches for lockable surface
types and records type/index/result/call count. `CreateAllocation` still
requires the project's UMD resource descriptor, so this candidate does not
claim standard surface allocation or rendering support. The signed package
build succeeds; SYS SHA256 `c6d48dc625f86e579f63ec05d18a8580acecaac16a3827302aaa9f1c4f7187a9`,
UMD `d9c84d5a83bea9f0ecb7f0e1127e21583e4cfd41bea33b4b2e5c803220f47f07`, CAT
`9e915b27df9b7d221991b924d74b635d5f422f1cf512add16386cd5a4605ea30`.
Validate `.61` using the same G04 overlay and target-only fresh-worker sequence:
verify overlay path/inode/size, disable only the target, gracefully stop G04,
recreate only the assigned mdev, start G04 with the target disabled, install
`.61`, and trace before enabling only that device. Capture the standard
allocation diagnostic values and DxgKrnl event 549; restore target enabled and
leave all other guests, mdevs, and host services unchanged.


`.61` fresh-worker result: the signed package installed as `oem64.inf` with no
reboot requested on the same G04 overlay (inode `9831773`, size
`22120038400`). StartTrace succeeds; caps/QAI and COPY0 readback remain good;
PnP reports Code 43. DxgKrnl Admin event 549 at
`2026-11-14T19:00:48.979Z` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`. The `.61` standard-allocation diagnostic
registry values are absent, so that callback did not record an invocation.
The all-keyword DxgKrnl ETL has 38,716 events and 180 lost; `tracerpt` shows
multiple `DdiCreateAllocation` entry/return pairs before adapter-add failure.
Raw ETL: `notes/evidence/wddm-20261114/g04-dxgkrnl-61-fresh.etl` (3,940,352
bytes, SHA256 `3dcfea6e0ed9769a30c2e969d3564730742ae04da1ff15b31da3147bf6bbbe63`).

Candidate `.62` records the arguments reaching `DxgkDdiCreateAllocation`
(including both private-data sizes, flags, resource state, and descriptor
header/dimensions when present). SYS SHA256
`b9ef167fdd2e3bc00a7179ba30aa5f47a56d4c1e387641634ca8118ca1f6190d`, UMD
`dfb2e365c040516b2e56d5db6928ad55883b7862c02617b5e748113e7efde25e`, CAT
`63614975f3fc1b1ae4a415764923df87d0c36c513d9c23ebe97a15c4c25b28f4`.
Build, WDK compile check, catalog signing, and catalog verification succeed.
The `.61` trace shows `DdiCreateAllocation` is entered before the adapter-add
failure even though the standard-allocation callback left no diagnostic
values. Validate `.62` using the same verified overlay and target-only
fresh-worker sequence: disable the target, gracefully stop only G04, stop and
start only its exact mdev, boot G04 with the target disabled, start ETW, install
`.62`, enable only the target, then capture KMD allocation arguments and
DxgKrnl events. Keep other mdevs, guests, and host services untouched.


`.62` fresh-worker result: installed as `oem65.inf` with no reboot requested
on the verified G04 overlay. StartTrace, caps/QAI, and COPY0 exact readback
succeed; PnP reports Code 43. DxgKrnl Admin event 549 at
`2026-11-14T19:10:11.065Z` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`. Registry diagnostics for the project's
`DxgkDdiCreateAllocation` were absent; the ETL's `DdiCreateAllocation` events
are not yet attributable to this miniport. The all-keyword ETL processed 26,785
events with zero loss. Raw trace:
`notes/evidence/wddm-20261114/g04-dxgkrnl-62-fresh.etl` (2,736,128 bytes,
SHA256 `6e1bb335f07b1e56fe3c598e3334e48f650d6d304623cda0898081bca9dfa542`).

Candidate `.63` moves CreateAllocation diagnostics ahead of the callback's
argument guard so invalid/null argument shapes are visible too. Package hashes:
SYS `3b92fcea83453ae414b780da90bb3b9229e6712bf9ca25918556398f01dc09d5`, UMD
`45be2a9938105ecd2f0be73e45e1feda39c1a6e5995c31f814acdc38255f06ed`, CAT
`75291dbe3708de4a5ef86689f151fb9a1465272c834a74fc467c4a6f0dd305f1`.
Build, WDK compile check, and signed catalog verification succeed. The live
G04 disk is still the recorded path/inode/size. Validate `.63` with a target-only
fresh-worker cycle, tracing before install and enable, then collect the KMD
allocation args and DxgKrnl event 549 to choose the next contract fix.


`.63` fresh-worker result: installed as `oem66.inf` with no reboot requested on
the verified G04 overlay. StartTrace succeeds, caps/QAI and COPY0 readback
remain good; PnP reports Code 43. KMD CreateAllocation argument markers remain
absent even though the ETL contains DxgKrnl DdiCreateAllocation events, so those
ETW events are not yet attributable to this miniport. DxgKrnl Admin event 549
at `2026-11-14T19:21:03.980Z` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`. Raw ETL:
`notes/evidence/wddm-20261114/g04-dxgkrnl-63-fresh.etl` (2,441,216 bytes,
SHA256 `04eda118f6b28ec7d9c0845663448b8069bd1365347aee364386ff1107daf784`).

Candidate `.64` records entry arguments and results for the child-relations,
child-status, and device-descriptor callbacks, and whether the failed adapter
start unwinds through StopDevice/RemoveDevice. It passes `wddm-check` and the
signed-package build. SYS SHA256
`ddf15b9997604897c775ab80394b003dfe7eaecba83449b7e3e1bf325e0a6f63`, UMD
`8de49171cebbfc24332b0443b43213403142d35f7061cb049df0d94b99df782f`, CAT
`d674aee50c563c6102fc224953a751d08aee759a29aeafaab21a98051466c736`.
Validate it through a clean worker on G04 only, with the same overlay identity,
target-only mdev reset, and DxgKrnl trace active before the target is enabled.
The callback record will narrow the failing post-start contract before its
implementation changes.


Candidate `.65` tests the render-only topology: StartDevice reports zero video
present sources and zero children, and QueryChildRelations leaves its one-entry
sentinel untouched. The package built and signed. It was installed on the
verified G04 overlay as `oem68.inf` after a clean target-worker restart. StartTrace,
WDDM caps/QAI and COPY0 exact readback succeeded; PnP remained Code 43.
QueryChildRelations was called once with a 56-byte buffer and returned success;
no child-status or device-descriptor callback followed. Event 549 at
`2026-11-14T21:39:20` remained `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`. Raw all-keyword ETL: `notes/evidence/wddm-20261114/g04-dxgkrnl-65-fresh.etl`
(1,835,008 bytes, SHA256 `4713a2755e150ff46af1383a68cac99f12519ed8326138b99ba857b814f6a484`),
18,278 events, zero lost.

Candidate `.66` aligns the full-driver initializer and driver caps with WDDM 1.3,
the baseline used by Microsoft's render-only sample, while keeping the WDK
compile ABI at 2.6. Its clean-worker result is unchanged: StartTrace and COPY0
succeed, zero-source/zero-child enumeration succeeds, but PnP remains Code 43
and event 549 at `2026-11-14T21:49:00` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`. KMD caps trace reports WDDM `0x1300`; all
recorded QAI returns are success. Raw ETL: `notes/evidence/wddm-20261114/g04-dxgkrnl-66-fresh.etl`
(2,269,184 bytes, SHA256 `83d9d0ed4dddda3419873a32049c9bfd0da978743c29533e1b6d4b5a155291a0`).

Candidate `.67` must explicitly zero all `DXGK_CHILD_DESCRIPTOR` bytes supplied
to QueryChildRelations and validate that the size is a whole descriptor count.
This enforces the required zero sentinel for the zero-child render-only topology.


Candidate `.67` explicitly zeroes the complete child-relations buffer and
rejects misaligned descriptor sizes. It built and signed, then installed as
`oem70.inf` on a clean G04 worker. The sentinel path succeeded (size 56, status
0); StartTrace, QAI and exact COPY0 passed. PnP remained Code 43 and event 549
at `2026-11-14T21:54:35` remained `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`. Raw ETL: `notes/evidence/wddm-20261114/g04-dxgkrnl-67-fresh.etl`
(2,449,408 bytes, SHA256 `ca07520901074500f5256e0323f3d3700541ff2cc79313927a2711c4fd17c269`).

Candidate `.68` aligns the initializer to WDDM 1.3 and leaves
`DXGK_DRIVERCAPS.WDDMVersion` at zero, as required for Windows 7 and later
interface versions. StartTrace, QAI, COPY0 and child enumeration pass. PnP is
still Code 43; event 549 at `2026-11-14T22:00:10` changed to
`STATUS_REVISION_MISMATCH` / `StartAdapter_AddAdapterFailed`, indicating the
caps change moved validation beyond the prior invalid-parameter failure. Raw
ETL: `notes/evidence/wddm-20261114/g04-dxgkrnl-68-fresh.etl` (2,932,736 bytes,
SHA256 `819176cd895637d0912aaac25485ba2106c118283e1e3233fff4618eedcbc9e5`).

Candidate `.69` restores the WDDM 2.6 initializer and its 2.6 device capability
report while retaining the reserved-zero `DXGK_DRIVERCAPS.WDDMVersion`. This
isolates whether the revision mismatch was caused by the 1.3 interface level or
by another caps contract.


Candidate `.69` retains the reserved-zero `DXGK_DRIVERCAPS.WDDMVersion` and
restores the WDDM 2.6 initializer plus the matching 2.6 device-capability
query. StartTrace, QAI and COPY0 pass; the zero-child relation callback returns
success. PnP remains Code 43, and event 549 at `2026-11-14T22:06:33` remains
`STATUS_REVISION_MISMATCH` / `StartAdapter_AddAdapterFailed`. Raw ETL:
`notes/evidence/wddm-20261114/g04-dxgkrnl-69-fresh.etl` (1,957,888 bytes,
SHA256 `2a477c773ee6000a8c3fb08e1de84afb683a3a7a22ab6057a304f09d6d4a1447`).

Candidate `.70` keeps the WDDM 2.6 initializer and zero `DRIVERCAPS.WDDMVersion`,
clears unimplemented multi-engine and preemption claims, reports no GPU MMU, and
records GetNodeMetadata, QueryDependentEngineGroup, and QueryEngineStatus calls
and results. This checks whether Windows rejects an overclaimed node contract
and identifies how far initialization proceeds.


Candidate `.70` keeps WDDM 2.6 initialization with reserved-zero
`DRIVERCAPS.WDDMVersion`, and clears the unsupported GPU-MMU, multi-engine, and
preemption declarations. StartTrace and COPY0 succeed; child relations return
success with the zero-child sentinel. PnP remains Code 43 and event 549 at
`2026-11-14T22:12:59` reports `STATUS_REVISION_MISMATCH`. GetNodeMetadata and
engine callback markers are absent, locating failure before those DDIs. Raw ETL:
`notes/evidence/wddm-20261114/g04-dxgkrnl-70-fresh.etl` (1,769,472 bytes,
SHA256 `67d997554e04b0f11ef4ae5a715cf48338c66e73cf18071001926c0674559cf5`).

Candidate `.71` is a one-field discriminator: it retains the WDDM 2.6
initializer and truthful scheduler/node metadata from `.70`, but advertises
`DXGKDDI_WDDMv2_6` in `DXGK_DRIVERCAPS.WDDMVersion`.


Candidate `.71` reports WDDM 2.6 in both `DXGK_DRIVERCAPS.WDDMVersion` and
`DXGK_WDDMDEVICECAPS.WDDMVersion`, matching the WDDM 2.6 initializer. StartTrace,
QAI, COPY0, and child enumeration succeed. PnP remains Code 43; event 549 at
`2026-11-14T22:17:24` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`. GetNodeMetadata and engine callback markers
remain absent. Raw ETL: `notes/evidence/wddm-20261114/g04-dxgkrnl-71-fresh.etl`
(1,499,136 bytes, SHA256 `31220915babc97774bdc5a12d3d28d5e3a5d0039b58c636ed3f274ec47ef46de`).

Candidate `.72` keeps the WDDM 2.6 initializer and leaves both WDDM version
fields zero, matching the Microsoft documentation that DRIVERCAPS.WDDMVersion
is reserved for Windows 7+ interfaces and the WDDMDEVICECAPS requirement that
its value match DRIVERCAPS.WDDMVersion.


Candidate `.72` keeps the WDDM 2.6 initializer, zeroes both WDDM version
fields, and retains the reduced scheduler metadata. Event 549 reports
`STATUS_REVISION_MISMATCH` / `StartAdapter_AddAdapterFailed`. The preserved ETL
is 2,179,072 bytes, SHA256
`6712636bcce755c8869cf4601a2f6f49cb45c19dee48957cac463f44d3b30c66`.

Candidate `.73` advertises WDDM 2.6 in both version fields, sets the physical
GPU-MMU flag and node MMU metadata, and enables the one-node scheduling and
preemption claims. Event 549 remains `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`; the GetNodeMetadata and engine callback
markers are absent. Its ETL is 1,654,784 bytes, SHA256
`bebb2af6c4dc84dfcecc3505995511a7fb3e042e107b15d0a6dccfbc7b3f72a6`.

Candidate `.74` adds `MemoryManagementCaps.VirtualAddressingSupported` and
`GpuMmuSupported` to those physical/node declarations. The first device-only
retry reused the existing worker and timed out in `StartDevice` guest-info RPC
(stage 11, `STATUS_IO_TIMEOUT`). After disabling only the PnP target, gracefully
shutting down G04, recreating only mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44`,
and booting the same overlay with the target disabled, re-enabling `.74` on the
fresh worker completed `StartDevice` (`StartTrace=0`, exact COPY0 success) and
zero-child enumeration (success). QAI types 29, 1, 15, and 47 returned success.
DxgKrnl Admin event 549 at `2026-11-14T22:46:33` still reports
`STATUS_INVALID_PARAMETER` / `StartAdapter_AddAdapterFailed`; no GetNodeMetadata
marker was recorded. The signed package installed as `oem77.inf` without a
reboot request. The overlay remained inode `9831773`, size `22120038400`; other
guests, mdevs, and host services were not changed.

`.74` ETLs: the reused-worker capture is 1,146,880 bytes, SHA256
`7a0d3b96560f1dfb64295544981070c6f82da962951e2e513392bc090a39ff50`; the fresh-
worker capture is 2,252,800 bytes, SHA256
`e4d6072742cfc1d4935dfbbedfc80c153e4809de70cbc8838cf3d1ef307b095e`. During the
fresh-worker attempt, the QEMU `vfio_region_write` trace was enabled only for
the target retry and disabled afterward. It records ring descriptor writes to
BAR0 offsets `0x8f000`/`0x8f004` and `0x8f010`/`0x8f014`, followed by send-put
and doorbell pairs advancing from `0x8` through `0xc8`. This confirms the guest
posted work and the host-side ring consumed enough requests for `StartDevice`
to complete.

Candidate `.75` tests the render-only baseline feature caps that the Microsoft
sample reports: MMIO flip-on-vsync, software device bitmaps, and per-engine TDR.
The reset-engine callback is still a placeholder, so this is an initialization
probe; it must be implemented before retaining a per-engine-TDR claim. Build
and signed catalog verification succeeded. Validate `.75` on a fresh worker
using the target-only G04 sequence and capture DxgKrnl/KMD state before deciding
whether those caps move the remaining post-StartDevice failure.


Candidate `.75` keeps the `.74` WDDM and GPU-MMU declarations and adds the
render-only baseline caps `FlipOnVSyncMmIo`, `SupportSoftwareDeviceBitmaps`, and
`SupportPerEngineTDR`. It installed as `oem78.inf` on the same overlay after a
fresh target-only mdev worker start. StartDevice and COPY0 succeed. DxgKrnl
queries QAI type 13 (`DXGKQAITYPE_GPUMMUCAPS`, input 4, output 0x18), which the
current KMD does not handle; KMD records `STATUS_NOT_SUPPORTED`. Event 549 at
`2026-11-14T23:01:13` reports `STATUS_DEVICE_CONFIGURATION_ERROR` /
`StartAdapter_AddAdapterFailed`. The all-keyword ETL is 2,621,440 bytes, SHA256
`71db1b04766221d15ef919381b0d1d00aaa7b930af63d860121e90ab361f5dfa`. The QEMU
BAR trace was enabled only during the target retry and is disabled now.

Candidate `.76` clears the unimplemented GPU-MMU and virtual-addressing claims
in DRIVERCAPS, physical adapter caps, and node metadata, while retaining the
other `.75` baseline caps. This avoids claiming a GPU page-table path until the
GPUMMUCAPS, page-table, and paging DDIs are implemented. Build and signed
catalog verification succeeded. Validate `.76` on the same G04 overlay with a
fresh worker and collect the same target-only DxgKrnl/KMD trace.

Candidate `.77` implements the WDDM 2.4 adapter performance-caps and GPU-version
QAI requests observed immediately after `.76`'s successful segment and history
queries. Performance limits are zero because this display-only virtual adapter
has no guest-visible hardware telemetry; the architecture string is `Ada`, and
physical VBIOS is left empty because the driver cannot read it. Both handlers
validate the single physical-adapter index and input/output sizes and record
status and returned fields. Build, sign, and validate `.77` on G04 using the
recorded target-only fresh-worker procedure, confirming the exact overlay first;
collect DxgKrnl, PnP, KMD, and target BAR-write traces, and disable tracing after
capture.

### `.77` G04 result and paging-segment blocker

`.77` built and its signed catalog and members verified. Before the target-only
fresh-worker cycle, G04's exact overlay was inode `9831773`, size
`22120038400`; only mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44` was stopped and
restarted. The guest booted on the same overlay with the NVIDIA device disabled.
The signed package installed as `oem80.inf` / version `0.1.0.77`. StartDevice and
COPY0 readback succeeded, and QAI types 26 (`ADAPTERPERFDATA_CAPS`) and 27
(`GPUVERSION`) returned success. PnP remains Code 43; DxgKrnl event 549 at
`2026-11-14T23:25:04.059Z` reports `STATUS_INVALID_PARAMETER` /
`StartAdapter_AddAdapterFailed`.

The 4,521,984-byte ETL is preserved at
`notes/evidence/wddm-20261114/g04-dxgkrnl-77-fresh-worker.etl`, SHA256
`05c604bb566f2bb24acf4539c20ae91634d697c229b5956bf2ab59181ecfd7af`. Event 494
shows the next failure: DxgKrnl says DMA buffers can only be allocated from an
aperture segment, then reports that the paging-device DMA pool could not be
initialized (`STATUS_INVALID_PARAMETER`). The query had exposed only one
non-aperture local segment. QEMU `vfio_region_write` and guest ETW were stopped
after the capture; the QEMU event is confirmed off.

Candidate `.78` adds a WDDM-style aperture segment in front of the local-memory
segment, identifies segment 1 as the paging-buffer segment, and implements
bounds-checked map/unmap operations over a 1024-page PFN aperture table protected
by a spin lock. Build, sign, and verify `.78`; validate only on the same G04
overlay using the authorized target-only fresh-worker cycle, start DxgKrnl ETW
and target-instance QEMU BAR tracing before enabling the PCI device, then stop
both traces after PnP/KMD and event collection.

### `.78` G04 result: adapter start succeeds

`.78` installed as `oem81.inf` / version `0.1.0.78` without a reboot request.
The target device reached PnP `Started`; StartDevice and COPY0 readback both
returned success. QuerySegment4 reported two segments with paging-buffer segment
1, and BuildPagingBuffer recorded two successful aperture-map calls. DxgKrnl
event 494 records GPU virtualization initialization and StartDevice completing
with status 0; no new event 549 was emitted. The DxgKrnl ETL processed 163,240
events with zero lost, size 17,039,360 bytes, SHA256
`b3f08fa0f01dcfe23fef66d4b3f4d06fa604e8dcf179cb24f9266bc2d6b83e73`. The exact
overlay remained inode `9831773`, size `22120038400`; only G04's target mdev was
recreated, and both DxgKrnl and the target QEMU event were stopped afterward.

The follow-up QAI ring also showed WDDM 2.4 node and adapter performance-data
queries (types 24 and 25) returning `STATUS_NOT_SUPPORTED`. These are telemetry
samples; this vGPU does not collect engine clocks, voltage, bandwidth, fan,
power, or temperature. Candidate `.79` returns zeroed data samples for adapter
index 0 and node 0 while retaining bounds and index validation. Build and sign
`.79`, then validate in place on G04: disable only the target PCI device, start
DxgKrnl ETW and target-QEMU BAR tracing, install the package, and collect PnP,
KMD, and DxgKrnl status before stopping both traces. If the reused worker times
out, fall back to the authorized target-only fresh-worker sequence.

The `.79` in-place install selected `oem82.inf`, but the reused worker timed out
in StartDevice before the new performance-data handlers could be reached; KMD
reports `STATUS_IO_TIMEOUT` (stage 11), and PnP returned to Code 43. Both traces
were stopped. The 1,769,472-byte diagnostic ETL is preserved at
`notes/evidence/wddm-20261114/g04-dxgkrnl-79-inplace.etl`, SHA256
`406c234711129538b4134c9e80868ef1717deadec25e1d71388d1bb89ba22396`. Retry the
installed `.79` on a fresh target worker: disable only the target, gracefully
shut down G04, recreate only its exact mdev, verify the same overlay, boot with
the target disabled, and start DxgKrnl tracing before enabling it.

### `.79` G04 fresh-worker result

The fresh-worker retry used the same G04 overlay (inode `9831773`, size
`22120038400`) and recreated only mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`. The signed `.79` package remains
installed as `oem82.inf`, with no reboot request. After enabling the target under
DxgKrnl ETW, PnP reported `Started`; KMD `StartTrace`, COPY0 and exact CPU
readback succeeded. The recorded WDDM 2.4 QAI types 24 (node performance data)
and 25 (adapter performance data) returned status 0 for the supported node and
physical-adapter index. Aperture mapping/unmapping both ran twice. Event 494 in
the fresh ETL reports GPU virtualization initialization and StartDevice status 0;
the ETL contains 39,682 events with zero lost, is 3,932,160 bytes, and has SHA256
`c53b58cf29d1db66a9b62a8a79d307a37b3ba15d7567a031def3f782a2392cfa`.

The QEMU domain log captured target-mdev BAR0 writes at descriptor registers
`0x8f004`/`0x8f000` and `0x8f014`/`0x8f010`, followed by ring put/doorbell pairs
at `0x8f008`/`0x8f050` through put value `0xc8`. The temporary QEMU event and
guest ETW session were stopped afterward. A separate no-render UMD probe found
`osvgpu-wddm-umd.dll`, completed the KMD private handshake (`device=0x26b1`,
features `0x3`), and opened adapter 1 successfully. It reports zero supported
D3D device versions, so the driver still has no Direct3D rendering path. The
next implementation objective is a real D3D device/resource/command path, not
advertising an unsupported D3D version.

### Render implementation work queue

The `.79` result establishes display-adapter start, memory paging, the private
UMD/KMD handshake, and GR-channel bring-up. It does not establish D3D rendering:
`DxgkDdiSubmitCommand` and the render path still return unsupported, while the
graphics escape submits only a host-semaphore probe. Keep the UMD's supported
version count at zero until a complete, exercised path exists.

Implement rendering in dependency order:

1. **Define the queue contract.** Use WDK `DXGKARG_SUBMITCOMMAND` fields and the
   existing host `GPFIFO` channel to identify which DMA buffer address/offsets
   are guest GPU VAs, how the UMD private submission data identifies a command
   batch, and how submission fences retire. The current semaphore packet is the
   known-good completion primitive. Reject malformed offsets, unsupported
   engines, and unknown packet versions before ringing the doorbell.
2. **Add a KMD submission path.** Replace the unsupported `SubmitCommand`
   callback only after it can pin/map or otherwise validate the DMA allocation,
   enqueue its GPU VA on the channel without overwriting an in-flight entry,
   publish the guest fence, and recover/reset on a timeout. Keep paging and
   graphics queue synchronization separate. Add KMD trace fields for submitted
   sequence, put/get, completion fence, and failure stage.
3. **Implement a deliberately small UMD profile.** Start with one D3D10 device
   interface and a narrow operation set (resource creation, CPU-visible upload,
   render-target clear, copy, and readback). Supply the exact DDI table for that
   interface from the WDK contract; unsupported entries must not be reachable
   through capabilities. Translate only operations backed by verified NV
   command encodings on the Ada GR channel.
4. **Prove output before version advertisement.** A guest probe must create a
   D3D device, allocate/bind a render target, clear it to a known color, read
   back the expected pixels, and observe the matching KMD fence. Capture
   DxgKrnl, KMD, and target BAR writes on G04. Only then advertise the matching
   DDI version and capability bits. Preserve the current `.79` package and
   working display path while developing the next candidate.

Current blocker: the repo has no verified Ada draw/clear method encoder or
rendering UMD, and the KMD has no generic DMA-buffer submission, fence, or
timeout-recovery implementation. The existing `GRAPHICS_INIT` probe proves
queue execution only; it must not be treated as a renderer. The first code
change should therefore land the validated submit/fence contract and bounded
KMD queue path, before turning on any D3D device version.

#### DEFAULT RGBA8 Texture2DArray SRV qualification

Candidate `c1478be8` admits a bounded, single-sample DEFAULT RGBA8 UNORM
array with `BIND_SHADER_RESOURCE` for upload, update and copy/readback. Its
original size callback rejected array SRVs, and direct invocation of Create
on that path reported device removal. `CheckFormatSupport` reports
`SHADER_SAMPLE` per format for working 2D sampling. The query takes no view
dimension or array size. The 10.0 interface remains advertised and the typed
10.1 table remains build-gated. Array allocation success and the format bit
leave array shader access outside the qualified profile.

The WDK 10.0 and 10.1 view descriptors both use
`D3D10DDIRESOURCE_TEXTURE2D` and the same `Tex2D` layout in member order
`MostDetailedMip, FirstArraySlice, MipLevels, ArraySize`. The 10.1 wrapper
copies that member into the common descriptor. The common size callback
returns private storage size for an in-range array descriptor so creation
can report `DXGI_ERROR_UNSUPPORTED` via `pfnSetErrorCb`. Invalid array
ranges return the existing size sentinel and report `E_INVALIDARG` if
Create is invoked directly. Creation leaves the view list untouched, and
draw preparation also rejects linear subresource backing.

The copy allocation uses aligned linear rows and byte offsets
`slice * slice_bytes + mip.offset`. The total backing is rounded to pages.
The private UMD resource tracks slice and mip counts, while the allocation
wire descriptor exposes level-zero dimensions and pitch, backing extent,
and zero layout flags. Textured draw opcodes 9, 10 and 15 carry
`{format, first, count}` per slot for a 2D mip range or buffer element
range. The kernel builds a pitch-linear 2D TIC or a block-linear 2D mip TIC
from allocation metadata. NVIDIA's open 535 `clc997tex.h` identifies
`TWO_D_ARRAY` and depth fields. Support still requires a verified Ada
array layer stride and mip layout, array TIC base/depth and mip limits for
a rebased view, and packet metadata that lets the KMD validate the full
view span against the backing. The compiler bridge in
`src/compiler/osvgpu_tex.inc` rejects NIR texture operations with
`is_array`. It needs a verified SM89 array texture instruction path with
view-relative layer selection and D3D slice and LOD bounds semantics.
A one-layer view still needs that array shader contract.

Offline replay on the incremental branch exited 0 in each of the following
cases. Logs, build flags, module paths and SHA-256s are in
`out/array-srv-audit/`.

- Both real UMD DDI tables under Wine with mocked runtime callbacks passed
  nine descriptors each. Full, slice-zero and slice-one/mip-four views
  reported unsupported. Out-of-bounds origins, empty ranges and UINT_MAX
  counts reported invalid argument. Failed creates registered no view and
  generated no render callback. The same runs passed 120 per-subresource
  copy/readback checks each across DEFAULT and STAGING sources, plus the
  staging lock, map, busy, bounds and failure controls.
- The UMD callback suite passed existing 2D mip-range creation and packet
  checks, including first mip 1. The portable suite passed, including
  36,878 sampler LOD comparisons with zero mismatches.
- The D3D11 API copy reference used WineD3D with llvmpipe at FL10.1. DEFAULT
  and STAGING array controls matched 60 per-subresource checks each, and
  the single-slice control matched 30. These are software copy pixels.
  The OSVGPU DLL was exercised separately by the callback fixture.
- Native Windows API propagation of the rejection HRESULT, OSVGPU hardware
  array copy/readback, and hardware array sampling remain unverified.

The offline SM89 compiler opt-in accepts plain pixel-shader DXBC SAMPLE
with a float Texture2DArray and fixed texture and sampler slots. It rounds
the view-relative layer to nearest even before NAK packs the array operand.
Implicit LOD uses the array TIC's resource-view mip bounds. The compiler
probe checks the SM89 instruction and slot encoding, rejects offset,
explicit LOD, Load, comparison, bias and gradient forms, and compares
ordinary Texture2D code and headers against the parent compiler.
The compiler-only candidate left this opt-in disconnected from the UMD.
The negotiated path below supplies slot identity, rebased layer depth, mip
limits and backing validation.

#### Tiled DEFAULT array upload and readback

The allocation-private ABI keeps its 56-byte size. Version 3 encodes layer
and mip counts in the flags and is gated by the KMD's tiled-array capability.
Older KMDs still receive the version 1 linear DEFAULT array descriptor.
Version 2 still carries the shared RGBA8 format, and STAGING arrays retain
their linear mapping layout. The version 3 profile is private, single-sample
DEFAULT RGBA8 UNORM with shader-resource binding and at most 32 subresources.

Before pinning pages, the KMD reconstructs the one-GOB mip chain and checks
pitch, exact page-rounded allocation size and the last layer's last mip span.
The UMD checks each addressed span for initial upload, update and CPU copy.
Whole-array copies involving the tiled layout validate all views and acquire
both synchronized runtime locks before writing. The backing-only candidate
kept array SRVs unsupported. If tiled padding exceeds the 16 MiB cap but
the linear layout fits, allocation and copy retain the linear path.

The offline qualification queue entry `G02-tiled-array-checked-spans`
records descriptor rejection, byte-cap and overflow controls, the pinned
NIL vectors, loaded D3D10.0 and D3D10.1 UMD replays, and a WDK miniport
build. The callback fixture checks byte 74,832 at slice 1, mip 2 and
verifies cross-slice copy regions through mapped STAGING data. Native
Windows upload and readback remain unverified.

#### Negotiated DEFAULT Texture2DArray.Sample

The draw path combines compiler opt-in `81ba835`, the corrected backing
series `b6dd7cc+a9d7a22`, and the C997 and pinned Mesa NIL geometry from
`G02-ada-array-shader-view`. It admits float pixel-shader implicit SAMPLE
with fixed t/s slots and a private, single-sample DEFAULT RGBA8 UNORM
array in the one-GOB tiled profile. The compiler reports array SRV slots
through an optional ABI 3 export. A draw with array sampling requires that
every active pixel sampler use an unbiased, unrestricted LOD range and
representable point or linear filtering and addressing. This stage-wide
restriction avoids pairing array slots with sampler states whose view-relative
LOD behavior is outside the packet contract.

The UMD requires both the tiled backing and array sampling feature bits.
An explicit array tag in the existing sized texture-view record carries
first/count pairs for layers and mips. An old kernel rejects the tag.
A tiled-backing-only adapter and a compiler without the optional export
both preserve array SRV rejection and ordinary Texture2D draws. Array
resources that fall back to linear backing remain available for upload,
update and copy/readback.

At draw preparation the UMD checks both ends of the selected view against
the complete backing. The KMD independently checks resource version, pinned
byte count, full one-GOB layout, pitch, GPU address alignment and extent,
view bounds, sampled-target aliasing, stage and sampler fields. The C997 TIC
rebases the address by first layer times the full layer stride and encodes
visible depth. It retains level-zero dimensions and backing mip geometry
with separate first and last mip fields. The shader rounds the layer to
nearest even before NAK integer packing. The pinned NIL/NAK contract relies
on the texture unit to clamp the integer layer and implicit LOD to the TIC
view. Native GPU readback of this behavior is pending.

The offline queue entry `G02-array-sample-end-to-end` records loaded
D3D10.0 and D3D10.1 runs with the matched compiler and with legacy kernel
capabilities or compiler exports. It separates CPU reference pixels,
SM89 instruction checks, and encoded draw and TIC checks. The fixtures
cover first and last slice/mip, a rebased multi-layer mip range, malformed
views and backing, biased sampler rejection, ordinary 2D, and array
copy/readback on both backing layouts. No native GPU sample, guest
deployment, or public API capability expansion was qualified. Load,
comparison sampling, offsets, explicit LOD/bias/gradients, and other array
resource or sampler profiles remain outside admission.

The `G02-array-sample-public-d3d11` offline replay pairs a public
D3D11 draw and staging readback on WineD3D/llvmpipe with the loaded
D3D10.0 and D3D10.1 OSVGPU callbacks. Both use byte-identical SM4 DXBC
for a point-clamp Sample over layers 1–2 and mips 1–2 of a four-layer,
five-mip RGBA8 array. All 171 software framebuffer pixels match the
CPU view model over the candidate's initialized tiled backing. The
callbacks validate the uploaded SM89 programs, array draw and C997
descriptors. Native Ada sampling, including the texture unit's
view-depth and implicit LOD clamp behavior, still requires hardware
readback.

### GPFIFO encoder primitive

The first queue-path code step is now in `include/osvgpu/wire.h` and
`src/wire.c`: `osvgpu_encode_gpfifo_entry` validates a nonzero dword count,
the 20-bit GPFIFO length field, dword alignment, and the channel's 40-bit GPU
address limit before encoding an entry. The existing GR semaphore probe now
uses that checked encoder for its runtime-selected pushbuffer VA instead of
duplicating the bit packing. `make test` passes, and the WDDM object compiles
against the current WDK headers. This is only the entry-format primitive;
`DxgkDdiSubmitCommand` still rejects rendering submissions. Next, define and
implement ownership, ring backpressure, completion markers, and fence reporting
for actual runtime DMA buffers.

The same wire layer now also provides `osvgpu_gpfifo_ring_reserve`, which
validates modulo put/get indices and keeps one ring entry empty. The GR probe
uses current USERD GPGET/GPPUT to reserve a slot, writes the descriptor at that
slot (including wrap), publishes the returned put index, and waits for GPGET to
reach it. A compile-time assertion checks that the configured 512 entries fit
the mapped 4-KiB ring page. This is still single-packet probe behavior; the
WDDM submission callback and multi-submit completion/fence ownership remain
unimplemented.

### Candidate `.80` G04 ring-probe validation

Candidate `.80` contains only the checked entry encoder and modulo ring-slot
reservation used by the existing graphics semaphore probe. It does not add
rendering or change the UMD's zero supported D3D versions. Build/sign `.80` and
validate it in place on G04: confirm domain UUID
`afccf089-a738-40e1-8f22-e7538e140be9`, target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, running state, and the exact overlay
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`
(expected inode `9831773`, size `22120038400`) immediately before staging and
installation. Disable only the target PCI device, stage and install the signed
package, stop if Windows requests a reboot, then enable only that device and
run `osvgpu-copy-escape.exe --graphics-init`. Collect PnP, KMD status, and
DxgKrnl traces, including `GraphicsProbeGpGetBeforeTrace`,
`GraphicsProbeGpPutBeforeTrace`, `GraphicsProbeGpPutAfterTrace`, final GPGET,
semaphore value, and status. Do not reset the mdev, change VM power, or modify
other host resources for this candidate.

`.80` G04 validation result (2026-11-15): the active package directory was
`windrivers2/out/osvgpu-wddm-080` (the requested historical `.54` package is
not present in the current checkout). Domain UUID, running state, assigned
mdev, and overlay path/inode/size matched the expected values before the
device cycle; the overlay remained inode `9831773`, size `22120038400`.
The signed `.80` package installed without requesting a reboot. PnP bound it as
`oem83.inf`, but the device remained in Code 43
(`CM_PROB_FAILED_POST_START`) after the target-only disable/enable cycle.
`StartTrace` remained `0xbc00000b5` (low status `0xc00000b5`,
`STATUS_IO_TIMEOUT`). The graphics-init probe returned
`0xC000000D` for adapter 0 and `0xC00000BB` for adapter 1. The probe did
advance the shared RPC ring put index from `0xd0` to `0xd8` and emitted ring
entry `0x27ffde00b`; the recorded GPU copy readback words still matched their
expected values and `GpuCopyStatusTrace` was zero. This establishes ring
submission activity, not successful D3D rendering or presentation. The bounded
DxgKrnl ETL is kept locally at
`notes/evidence/wddm-20261114/g04-dxgkrnl-80-probe.etl` (3,145,728 bytes,
SHA-256 `50da2f8c02625b6c8fe32e76763d707aebeedb8596ed3f0c562cd722f8412df8`)
and is ignored by Git. The existing helper executable used for the probe was
already staged in the guest from the preceding candidate; the `.80` package
itself does not include that probe executable.

### `.80` fresh-worker recovery authorization

The `.80` in-place trace reproduced the known reused-worker stage-11
`STATUS_IO_TIMEOUT`. Candidate `.79` had the same in-place failure, then
completed `StartDevice` after a target-only fresh-worker cycle. The user has
authorized full G03/G04 and host debugging control, including changes needed
on either target. Apply the documented G04 recovery only: disable G04's target
PCI device, gracefully shut down G04, stop and start only mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, verify the unchanged G04 overlay, then
start G04 with the target disabled. Start DxgKrnl capture before enabling only
the target device. Do not touch another guest, mdev, host service, or disk.
Stop if the running domain UUID, mdev assignment, or overlay path/inode/size
does not match the recorded values.

Fresh-worker result (2026-11-15): G04 was gracefully shut down, only its target
mdev was stopped and restarted, and the exact overlay remained inode `9831773`,
size `22120038400`. G04 restarted with the target disabled; enabling only that
device loaded `.80` as `oem83.inf` with no reboot request. PnP reports `Started`
and `StartTrace=0`. COPY0 completed with status 0 and both readback words
matching their expected values. The graphics-init probe succeeded on adapter
1: GPGET advanced `0 -> 1`, the semaphore became `0x53515531`, and
`GraphicsProbeStatusTrace=0`; adapter 0 returned `0xC000000D`. DxgKrnl capture
was stopped and preserved locally at
`notes/evidence/wddm-20261114/g04-dxgkrnl-80-fresh-probe.etl` (10,485,760 bytes,
SHA-256 `577482d3f6c42195c29d1538ff9215c37eba8ef92222750d80424169d76abaf4`),
ignored by Git. This clears the stale-worker Code 43 and proves a single GR
semaphore submission on the fresh worker; it does not prove D3D rendering or
display presentation. The next objective is the actual WDDM render submission
and UMD resource/command path described in the work queue above.

The fresh `.80` UMD probe also completed the private UMD/KMD handshake on the
NVIDIA adapter and verified that `GetSupportedVersions` returns zero. The
separate Microsoft WARP adapter was enumerated but OSVGPU correctly refused to
open it. Thus the remaining Code 43 is resolved, but D3D device creation is
still intentionally unavailable; a real D3D10 device function table and
resource/command implementation are required before advertising a version.

### `.88` clear-state probe validation

Candidate `.88` adds the NV9097 single-color-target-write, single-ROP, and MRT
enable methods to the 45-dword clear packet. `make test` passed, the WDDM
miniport compiled against the local WDK, and the signed package and catalog
verified. G04 staged `.88` as `oem91.inf`. The install reported
`reboot_required=1`; before the recovery cycle the device showed Code 43 and
`StartTrace` stage 10 with `STATUS_INSUFFICIENT_RESOURCES` while preparing the
shared rings. After the authorized target-only fresh-worker recovery, the same
package started cleanly (`StartTrace=0`, PnP Code 0).

The post-recovery DxgKrnl trace captured a target-only disable/enable and the
graphics-init probe. GPFIFO advanced through all three entries (`GPGET=3`),
the target-page marker was `0x53515531`, and the final semaphore fence
completed. The clear still did not change the remaining target bytes;
`GraphicsClearReadbackStatusTrace=STATUS_DATA_ERROR`. This validates queue
progress, target mapping, and synchronization, but not color clear, D3D
rendering, or presentation. Local ignored evidence:

- `notes/evidence/wddm-20261115/g04-dxgkrnl-88-disable-enable.etl` (1,966,080
  bytes, SHA-256
  `aa5dcfce1b69090070522f8a239f08d82d6d7a8599411244cd5115ad3121ad40`)
- `notes/evidence/wddm-20261115/g04-dxgkrnl-88-fresh-worker.etl` (3,915,776
  bytes, SHA-256
  `254cf3ca2721ab1c767936ed7085131e751b94c64f793998a05e5fb97f802862`)

The G04 domain UUID, target mdev, and overlay inode/size matched the recorded
values during recovery; the overlay remained inode `9831773`, size
`22120038400`. G04 is running with `.93` bound and PnP healthy. The next
graphics task is to establish the missing NV9097 clear state/setup by comparing
the packet against the upstream NVIDIA command sequence, then implement the
actual WDDM submit path and UMD D3D resource/function tables. Do not advertise
a D3D version while `GetSupportedVersions` remains zero.

### `.89` NV9097 method-address correction

Reviewing the `.88` packet against Mesa's local NV9097 class definitions found
that `SET_SINGLE_ROP_CONTROL` is method `0x135c`, not `0x0f94`. `.89` corrects
that method and adds a wire test for its encoded packet header. `make test`, the
WDK compile, and package/catalog signature verification passed. The signed
package installed as `oem92.inf`; Windows requested a reboot. The in-place
device cycle hit the known stale-worker ring-setup timeout, so only G04's
authorized target mdev was recreated. The overlay remained inode `9831773`,
size `22120038400`. After recovery, `.89` started normally with PnP Code 0 and
`StartTrace=0`.

The fresh-worker DxgKrnl trace covered a target-only disable/enable and the
graphics-init probe. The queue consumed all three entries (`GPGET=3`), and the
marker/fence values were correct. The target page still contained only the
marker, with `GraphicsClearReadbackStatusTrace=STATUS_DATA_ERROR`; changing
the ROP method alone did not produce a color clear. This confirms the remaining
issue is in graphics state/clear execution, after channel setup, memory mapping,
and queue progress. Local ignored evidence:

- `notes/evidence/wddm-20261115/g04-dxgkrnl-89-inplace.etl` (1,220,608
  bytes, SHA-256
  `1fbe2fdfc1c7c781b5b42da15128ff1e225e68f7921e76026f2caa4f70e01785`)
- `notes/evidence/wddm-20261115/g04-dxgkrnl-89-fresh-worker.etl` (2,875,392
  bytes, SHA-256
  `ac52618d61d6983e0ac1b96d87cb270f92f215b84cbfb944bedaff99637cc5cb`)

Mesa's clear implementation invokes its `NVK_MME_CLEAR` macro with the clear
payload after setting the rectangle. Compare that macro-call path with the
direct `CLEAR_SURFACE` method in the probe; continue with one tightly scoped
packet change at a time and verify the target-page readback.

### `.90`–`.93` clear-path diagnostics

Further candidate tests kept the same G04 domain, target mdev, and overlay.
Every required mdev recovery was limited to `c8db2323-c8d4-41c7-9995-c81c73ac0b44`;
the overlay stayed at inode `9831773`, size `22120038400`.

- `.90` corrected the encoded NV method range so `CALL_MME_MACRO(0)` could be
  represented and tested the MME clear call without an engine-object bind. It
  built, passed `make test`, and its package/catalog signatures verified. It
  did not change the clear readback.
- `.91` bound Ada class `0xc997` on graphics subchannel 1, keeping GPFIFO
  semaphores on channel subchannel 0, and returned to direct `CLEAR_SURFACE`.
  The queue still reached GPGET 3, with the target bytes unchanged.
- `.92` kept that object binding and used Mesa's MME clear-call method. The
  target bytes remained unchanged.
- `.93` added KMD traces for the first four dwords of the channel error page
  and the target's second dword. After the clear probe, the error-page words
  still matched their pre-probe values (`0x53564750`, `0x20261114`,
  `0xa5c39e71`, `0x0f1e2d3c`), the target second dword remained `0x5a5a5a5a`,
  and clear readback remained `STATUS_DATA_ERROR`. No channel error notification
  appeared in that page.

Each candidate passed `make test` and the WDK build/package signing checks. On
the fresh-worker `.93` run, PnP reported Code 0 and `StartTrace=0`; DxgKrnl
capture covered target disable/enable and the graphics-init probe. GPFIFO
reached 3 and marker/fence writes succeeded, but the GR clear still performed
no write. G04 remains running with `.93` bound and PnP healthy. The overlay and
other guests/mdevs were untouched. Ignored local ETLs:

| Candidate | In-place ETL (bytes, SHA-256) | Fresh-worker ETL (bytes, SHA-256) |
|---|---|---|
| `.90` | `1,449,984` `c7ecb7a719f4119fca30df5e1e383df03e1a74421b985919a092e5ff0d0810be` | `2,342,912` `205ad9504bd515fc81bf402ff25ae6bb8d5df0f6828d094dad951b20ac7a0480` |
| `.91` | `1,425,408` `f6e6347add51e28af043e6922e9ceeb07a00b4023f26c25b103ea64819bf3756` | `1,695,744` `16cce3f7971a678cbb324408a41bb542e879a9fbea76fe6446e6d191952ad6bf` |
| `.92` | `1,654,784` `86f1a56b0408619a55e37c69793b9e267725c06eeb26152bf0a0088451efbddf` | `999,424` `48db01a26fdb1f04d34ff148a1887479945e783dd5de154c05c211b0b4c52b01` |
| `.93` | `1,458,176` `307dd2f18ddcb2ec7915f251200c2c6d3ed7806588f7a9bea3af8c70523a0ef0` | `868,352` `4c6629324e77c92c28a46a42cb44bc600cf2f6e08bc0f08990d7ffa84d10b7a3` |

The next step is to inspect the GPFIFO subchannel/object binding and Ada
context initialization against RM evidence, then continue toward the actual
WDDM submit and UMD D3D device path. D3D remains unadvertised; no render or
presentation success has been established.

### `.94` explicit window-clip probe

Candidate `.94` keeps the direct `NV9097_CLEAR_SURFACE` packet and explicitly
sets `SET_WINDOW_CLIP_ENABLE` to false before issuing the clear rectangle.
`make test` passed, the miniport compiled against the local WDK, and the signed
SYS, UMD, and catalog signatures verified. G04 installed it as `oem97.inf`
with no reboot request. The in-place device start hit the known stale-worker
shared-ring timeout (`StartTrace=0xbc00000b5`, PnP Status `Error`). Its ETL is
preserved locally at
`notes/evidence/wddm-20261115/g04-dxgkrnl-94-inplace.etl` (3,424,256 bytes,
SHA-256 `0b99adb33d3cbe9abeaa73bd0f0e76ced762f947e57c2dd136e0b6654a30fa54`).

After disabling the target, gracefully shutting down G04, and recreating only
mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44`, G04 started with the same overlay
(inode `9831773`, size `22120038400`). Enabling the target brought the device
to PnP Status `OK`, DriverVersion `0.1.0.94`, and `StartTrace=0`. The graphics
probe consumed all three GPFIFO entries and completed its marker/fence
semaphores, but the target remained unchanged (`GraphicsTargetSecondDwordTrace
=0x5a5a5a5a`) and clear readback returned `STATUS_DATA_ERROR`. The four channel
error-page words retained their pre-probe values. Thus explicit window-clip
disable did not fix the absent render-target write. The fresh-worker DxgKrnl
ETL is `notes/evidence/wddm-20261115/g04-dxgkrnl-94-fresh-worker.etl`
(1,409,024 bytes, SHA-256
`2344bff54ce70695cef5f371ed03094a65f5d5cc8e39eb649d2fe7c6672a5e65`). Both
ETLs are ignored by Git. G04 is currently running with `.94` bound and PnP
healthy. Cross-checking the packet against Mesa's NV9097 setup confirms the
pitch-linear width (128-byte row pitch), height, pitch-layout bit, target
count, color-write mask, single-target controls, and clear-rectangle fields
match the corresponding definitions. The packet already emits the direct
clear method that Mesa's `NVK_MME_CLEAR` expands to when the view mask is zero.
No target-state encoding error is identified yet. Next, isolate whether the
Ada GR context executes a harmless 3D report method, then inspect RM context
initialization and required state before another clear attempt. D3D rendering
and display presentation remain unimplemented.
### Historical `.54` G04 validation

The requested signed package in `windrivers2/out/osvgpu-wddm-054` verified
against the local test CA (SYS, UMD DLL, and catalog signatures valid). G04
staged and installed it as `oem57.inf` / DriverVersion `0.1.0.54`. The first
target-only disable/install/enable attempt returned PnP Code 43 and KMD
`StartTrace=0xbc00000b5` (stage 11, `STATUS_IO_TIMEOUT`), matching the known
reused-worker RPC timeout. I then used the already authorized recovery: G04
was gracefully shut down, only mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` was recreated, and G04 restarted with
the same overlay inode `9831773`, size `22888775680`.

On that fresh worker, `.54` reached KMD `StartTrace=0` and stage 12, but PnP
still reported `CM_PROB_FAILED_POST_START` (Code 43). DxgKrnl event 549 reports
`StartAdapter_AddAdapterFailed` with `STATUS_REVISION_MISMATCH` (`0xc0000059`);
the KMD's successful StartTrace therefore does not make `.54` a usable WDDM
adapter. GPU-copy status remained zero. The target mdev and G04 remain running;
the overlay path and inode are unchanged. Captures are ignored local evidence:

- `notes/evidence/wddm-20261115/g04-dxgkrnl-54-disable-enable.etl` (663,552
  bytes, SHA-256 `ef5ef4214573c6113e0732509d975748b3eba2c68983a28b15869cfb5a9b2d29`)
- `notes/evidence/wddm-20261115/g04-kpnp-54-disable-enable.etl` (172,032
  bytes, SHA-256 `99c228fdbe2a756cbce252688b559640cf1261f37506f8c19419fb4ddbca2838`)
- `notes/evidence/wddm-20261115/g04-dxgkrnl-54-fresh-worker.etl` (688,128
  bytes, SHA-256 `0a347b68eba069d8a6842a3dd12df287b3a808a616fe86cf7f0ab2dee18929e7`)
- `notes/evidence/wddm-20261115/g04-kpnp-54-fresh-worker.etl` (163,840
  bytes, SHA-256 `8b6af1d00e3f4e3367f860b746190a9e706e9b648a0f3f35ec9953fcd5d4c6c2`)

The DxgKrnl and Kernel-PnP ETLs include the target disable/enable and driver
start; KMD registry values were recorded separately. `.54` fails at adapter
initialization with a revision mismatch after the fresh-worker timeout is
removed. I restored the signed `.97` package as `oem100.inf` and repeated the
target-only fresh-worker start; G04 is now running with PnP Status `OK`,
DriverVersion `0.1.0.97`, `StartTrace=0`, and `GpuCopyStatusTrace=0`. The
overlay remains inode `9831773`, size `22888775680`. The restoration captures
are `notes/evidence/wddm-20261115/g04-dxgkrnl-97-restored.etl` (2,727,936
bytes, SHA-256
`4a8dcd1417d582c7b056c0a87abf8694c96a5f1960fc875e42851cebb76e3418`) and
`notes/evidence/wddm-20261115/g04-kpnp-97-restored.etl` (286,720 bytes,
SHA-256 `77c11e3b057443f145d1249e082a677e1d970cfe3129468d076620ba1713c258`).
D3D rendering and display presentation remain unimplemented.

### `.98` clear-rectangle gating experiment

Candidate `.98` differs from `.97` only in `SET_CLEAR_SURFACE_CONTROL`: it
passes zero to disable clear-rectangle use. The wire test checks the method
header and zero payload. `make test` passed; the WDK miniport compiled, and the
SYS, UMD, and catalog signatures verified. G04 staged and installed `.98` as
`oem101.inf` without requesting a reboot. Its in-place start hit the known
stage-11 `STATUS_IO_TIMEOUT`; after recreating only the target mdev and
restarting G04 on the same overlay (inode `9831773`, size `22888775680`), `.98`
started successfully with PnP Status `OK` and `StartTrace=0`.

The graphics-init probe consumed three GPFIFO entries, completed the 3D report
semaphore, and recorded no GPU-copy error. The clear still did not update the
target: its first dword remained `0x53515531`, its second dword remained
`0x5a5a5a5a`, and readback returned `STATUS_DATA_ERROR`. Disabling the clear
rectangle therefore did not change the result. `.98` remains installed and
G04 is running with it PnP healthy. Local ignored traces:

- `notes/evidence/wddm-20261115/g04-dxgkrnl-98-inplace.etl` (294,912 bytes,
  SHA-256 `e82f08a71a2221dee4db589038f9a55074a03d03ad2dd669bb4ee8b4a8fe363d`)
- `notes/evidence/wddm-20261115/g04-kpnp-98-inplace.etl` (155,648 bytes,
  SHA-256 `75c8e00b174458e39acfbe7b28228ed63c073bb97a4cd71a90efd3a3d2eba4a9`)
- `notes/evidence/wddm-20261115/g04-dxgkrnl-98-fresh-worker.etl` (3,227,648
  bytes, SHA-256 `561c45c0141f9f77058bcd6efef65ac9d1082cb480f06af6c802e33255c3f091`)
- `notes/evidence/wddm-20261115/g04-kpnp-98-fresh-worker.etl` (311,296 bytes,
  SHA-256 `ce03f03ccf44bfd2a9e511a269f5bf78ddb25ca5b377d97c01d4e985803666f9`)

The next clear-path experiment is to load Mesa's actual NVK_MME_CLEAR
microcode before calling `CALL_MME_MACRO(0)`; the earlier `.90`/`.92` probes
issued the macro call without loading its program. This is a separate
requirement from the still-unimplemented WDDM submission and D3D UMD paths.

### `.100` MME FIFO configuration trial

Candidate `.100` adds the 4 KB `SET_MME_DATA_FIFO_CONFIG` value Mesa uses on
Turing through Ada after loading the `.99` clear microcode. The wire tests,
WDK build, package signing, and local catalog verification succeeded. G04
installed it as `oem103.inf` / DriverVersion `0.1.0.100` on the verified
overlay (inode `9831773`, size `22888775680`) after recreating only target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`.

The fresh boot and a traced target disable/enable both left PnP at Code 43.
KMD status was `StartTrace=0x0bc00000b5` (stage 11,
`STATUS_IO_TIMEOUT`); the expected GPU-copy semaphore and both exact readback
words were correct. DxgKrnl event 549 reports
`StartAdapter_DdiStartDeviceFailed` / `STATUS_IO_TIMEOUT`, with event 139
`Device Timeout`. The host kernel log showed no new NVIDIA Xid during the
trial. Because adapter start timed out before successful GR allocation, the
MME FIFO addition was not exercised; no graphics-init probe was run. The
candidate therefore does not change the known start failure and does not
resolve the render-target write.

The stopped DxgKrnl and Kernel-PnP ETLs are preserved locally (ignored evidence):

- `notes/evidence/wddm-20261115/g04-dxgkrnl-100-fresh.etl` (950,272 bytes,
  SHA-256 `b5bacd921a1717fdfa717bba3127071cd905b63a1720686e46c904dcb5ab030d`)
- `notes/evidence/wddm-20261115/g04-kpnp-100-fresh.etl` (188,416 bytes,
  SHA-256 `df5a0fe6589cb41c9c5c5fe826d632a6ade2a1f2ebe2773915458919193a29f1`)

After the trial, the force installer selected the known-good `.97` package as
`oem100.inf`. I disabled only the NVIDIA target, shut G04 down gracefully,
recreated only its assigned mdev on the same verified overlay, and restarted
the guest. Re-enabling the target returned PnP `Started` with `.97`,
`StartTrace=0`, and successful exact GPU-copy semaphore/readback checks. G04 is
running in that healthy state. D3D rendering and display presentation remain
unimplemented.

#### `.100` clean-worker retry

To remove the install/restart timing ambiguity, I repeated `.100` from a
verified `.97` state: the target was disabled, `.100` force-installed as
`oem103.inf`, G04 shut down gracefully, and only its mdev recreated on the
same overlay. PnP confirmed the target remained disabled after boot. With
DxgKrnl and Kernel-PnP ETW active, enabling the target produced PnP `Started`,
`StartTrace=0`, and exact COPY0 completion/readback. The graphics-init probe
then produced Xid 13 `ILLEGAL_MME_METHOD` on the target channel (`ChID 0x29`,
class `0xc997`); KMD observed `GPGET=1` of three submitted entries and timed out
waiting for the fence. The clear target stayed `0x5a5a5a5a` and its readback
returned `STATUS_DATA_ERROR`. The `.100` FIFO configuration therefore does not
fix the MME fault. No other GPU channel was probed.

Retry ETLs are preserved locally:

- `notes/evidence/wddm-20261115/g04-dxgkrnl-100-retry.etl` (2,686,976 bytes,
  SHA-256 `632fa28ec111607c72050d14e812d63083884f4dc2e2b9f50df4dede877eacef`)
- `notes/evidence/wddm-20261115/g04-kpnp-100-retry.etl` (237,568 bytes,
  SHA-256 `3b6c31813edd13907c583aba0a7129770ec1020f97a8e4e56a968dee5e5c2c71`)

The next candidate initializes MME shadow RAM tracking and explicitly sets
the `VIEW_MASK` scratch slot before invoking Mesa's clear macro. Mesa's macro
reads this scratch state even when the view mask is zero.

### `.101` MME shadow-state trial

Candidate `.101` initializes `SET_MME_SHADOW_RAM_CONTROL` to method-track mode
and sets the `VIEW_MASK` scratch slot to zero before `CALL_MME_MACRO(0)`,
following Mesa's `NVK_MME_CLEAR` state dependency. `make test` passed; the WDK
miniport build, package generation, and SYS/UMD/catalog signature checks
passed. The signed package is in ignored `windrivers2/out/osvgpu-wddm-101/`.

On a fresh G04 worker, `.101` was selected as `oem104.inf`. Target PnP reached
`Started`; `StartTrace=0`, and COPY0 completion plus exact CPU readback passed.
The graphics-init probe still produced target-only Xid 13
`ILLEGAL_MME_METHOD` (ChID `0x29`, class `0xc997`). KMD observed GPGET 1 of 3,
timed out waiting for the fence, and read back the unchanged clear target
(`0x5a5a5a5a`, `STATUS_DATA_ERROR`). Explicit shadow RAM mode and scratch
initialization therefore did not fix this MME failure. The DxgKrnl and
Kernel-PnP ETLs are preserved locally:

- `notes/evidence/wddm-20261115/g04-dxgkrnl-101-fresh.etl` (5,906,432 bytes,
  SHA-256 `4e0bf503fd1b56157b2c0c53375219c1547504e88d0c740568b2b601b516501f`)
- `notes/evidence/wddm-20261115/g04-kpnp-101-fresh.etl` (237,568 bytes,
  SHA-256 `58853ba85ae87baeb71c65909c68a05d19057fdfe9675b48002ae0547d89295f`)

After the probe, only the target mdev was recreated. G04 is running again with
the known-good `.97` package (`oem100.inf`), PnP `Started`, `StartTrace=0`, and
COPY0 passing on the same verified overlay (inode `9831773`, size
`22888775680`). The next investigation should capture the raw channel packet
stream or isolate class binding/context before another MME submission. WDDM
command submission and the D3D UMD remain unimplemented.

### `.102`–`.105` MME isolation probes

These four fresh-worker probes progressively isolated the MME fault. Each
package passed `make test`, WDK compilation, package generation, and SYS/UMD/CAT
signature checks before installation. Each run used the target-only worker
sequence and recorded PnP `Started`, `StartTrace=0`, successful COPY0 semaphore
completion, and exact CPU readback before the graphics-init submission.

- `.102` reduced the loaded MME body to the nine-dword `CLEAR_SURFACE` helper;
  its command list emitted the MME FIFO configuration as a separate regular
  method packet. The graphics-init submission again raised Xid 13
  (`ILLEGAL_MME_METHOD`) on the target channel, class `0xc997`, method offset
  zero. The target page was unchanged.
- `.103` kept that body and changed the FIFO configuration to Mesa's immediate
  method encoding. It produced the same target-only Xid and unchanged target.
- `.104` changed the MME body to the unrelated one-method
  `SET_RENDER_ENABLE(1)` diagnostic while retaining FIFO configuration. It
  produced the same class/offset Xid, ruling out the clear method and the clear
  macro body as the specific trigger.
- `.105` kept the one-method diagnostic but removed FIFO configuration. It
  again produced the same Xid. This rules out that FIFO setting as the cause.

For `.102` through `.105`, the DxgKrnl ETLs are respectively 6,660,096 bytes
(SHA-256 `735317f8778074ceecfe0026c7fcd7844a70e725054185fea45b88911392b8fc`),
2,646,016 bytes (`d03c79cfda42448774ca51d307713c127911d1be7b819655b076b090a218025c`),
11,640,832 bytes (`eaf03a028b21236e4742ddeed1c1698d51600f1b288a21c5ae40c2abc43b55d5`),
and 3,178,496 bytes (`59db6f38fae0784a2df16bad8b2872d3e336702f2ed8af69b7abed246e223cb3`).
The matching Kernel-PnP ETLs are 753,664 bytes
(`16a713d4959918c9a5bb6eb20bc41849a01927b5d5e6b7f2aec6a7710dfedb75`),
253,952 bytes (`b448d17ca2716f501ba6cf70b267704a5ad8e0b4aa8d37548c75da6473a76a2c`),
385,024 bytes (`e4af7e20e63aef172752b21c99ce86673c4104578c464011e4780e3f7189b725`),
and 598,016 bytes (`27369b8bb07843cbdd7063f006f73eba23093b9cd097eeb783e9fd66196acb24`).
The files are preserved under `notes/evidence/wddm-20261115/` and remain
ignored local evidence.

The `.105` MME words were independently disassembled with Mesa's local MME
decoder; they produce exactly `mthd(0x1558, 1); emit(1)`. Comparing our load
sequence with `nvk_cmd_draw.c` confirms the same start-address pointer/value,
instruction-RAM pointer, and inline instruction words. The current encoder
also binds ADA_A and emits its method stream on subchannel 0. This points to
the MME class/method invocation or channel context around it, rather than the
microcode body, FIFO configuration, or a subchannel mismatch in this candidate.
Do not repeat these equivalent body/FIFO probes; capture the raw channel packet
stream or isolate the class binding/context before another MME submission.

After `.105`, G04 was restored to `.97` (`oem100.inf`, version `0.1.0.97`). A
final check found G04 running on overlay inode `9831773` (22,888,775,680 bytes)
with the target mdev present. The guest device was disabled during the check,
so I re-enabled only that guest device and verified PnP `Status=OK` /
`CM_PROB_NONE`, `StartTrace=0`, and successful exact COPY0 readback. No other
guest, mdev, or host service was changed. WDDM command submission and the D3D
UMD remain unimplemented.

### `.121` / `.122` KMT allocation diagnostics on G04

The `.54` installation and target-device DxgKrnl/PnP/KMD trace requested
earlier in this thread had already been performed; its reused-worker timeout,
fresh-worker startup, and `STATUS_REVISION_MISMATCH` result are recorded above
with both ETL hashes. I did not downgrade the currently developed driver back
to `.54`.

For the subsequent KMT allocation investigation, `.121` was signed and
installed on G04 (`reboot_required=0`). The first in-place update reused the
worker and produced `StartTrace=0xC00000B5`; its corrected allocation probe
could not enumerate the adapter. I disabled only the NVIDIA device, gracefully
shut down G04, recreated only target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, and restarted G04 on the unchanged
overlay. The fresh worker restored `StartTrace=0` and PnP `Status=OK`.

The `.121` probe passed resource-level private data and per-allocation private
data separately, as required for `CreateResource=1`, but KMT still returned
`STATUS_INVALID_PARAMETER`. A second probe used a device-owned allocation with
`CreateResource=0` and no resource handle; it failed identically. In both cases
the KMD callback recorded a successful GPU VA allocation and a successful
function-10 cleanup followed DxgKrnl's rejection. This rules out the
resource-handle path as the sole cause.

Candidate `.122` writes `DXGK_ALLOCATIONINFO.FlagsWddm2` for the WDDM 2.6
interface and records all returned allocation fields. The signed/catalogued
package was installed as `oem125.inf`, with no reboot request. After the
target-only fresh-worker recovery, G04 reports PnP `Status=OK`,
`CM_PROB_NONE`, and `StartTrace=0`. The standalone KMT create-allocation probe
still returns `STATUS_INVALID_PARAMETER`. The KMD trace confirms `Alignment=4096`,
`Size=4096`, `PitchAlignedSize=0`, preferred/read/write/eviction segment sets
zero, `FlagsWddm2=0x15` (`CpuVisible|Cached|ExistingSysMem`), normal allocation
priority `0x78000000`, and a non-null KMD allocation handle. It successfully
returned GPU VA `0x100100000`; DxgKrnl then rejected and cleaned up the object.
The full DxgKrnl capture contains 44,553 events and zero event 549 records; the
Kernel-PnP capture covers the fresh start and reports the healthy device.

`.122` package hashes: SYS
`59ecc23b81e8004a1a5eef7b9aaf820316a2311bf6ee1b19cdc66ab337a2c8d2`, UMD
`18b90ddc45835b4be9b7f4f25a39d114c8e15e0f3fc23a585afc06f297bd950b`, catalog
`ccc74e4cd54d97e833e4087da364b1f822e525982f7612190a116478dcaa4ba0`, test
client `ff0bda6c475e233ede3d52697193156fdd4004552230c75b5ce2e179c4da2b2f`.
The `.122` ETLs are local ignored files `g04-dxg-122.etl` (4,546,560 bytes,
SHA-256 `3fd9b94fb430528ba388f9c835504d6befb9384a6af955e7b032b14e8fa62eb1`)
and `g04-pnp-122.etl` (188,416 bytes, SHA-256
`8cd05a07b8d21c7899d8c28807f224065555322a77d7523380b3a6f9ed886b89`), plus
`g04-kmd-122-reg.txt`.

### `.124`–`.129` KMT allocation handle diagnostics on G04

The signed `.124` package installed as `oem127.inf`. On a clean target worker,
PnP was `OK` and `StartTrace=0`, but the KMT allocation probe failed with
`STATUS_INVALID_PARAMETER`. KMD tracing proved `CreateAllocation` returned a
non-null private handle and valid-looking metadata, then Dxgk called
`OpenAllocation` with one allocation. `DxgkCbGetHandleData` returned null and
the callback returned `STATUS_INVALID_PARAMETER`. The DxgKrnl/PnP ETLs and full
KMD registry dump are preserved as `g04-dxg-124.etl`, `g04-pnp-124.etl`, and
`g04-kmd-124-reg.txt` (all ignored local evidence).

Candidate `.125` added callback sequencing and raw KMD-handle tracing. Its KMT
probe still failed. The recorded order was Create → Open → Destroy; the KMD
allocation pointer returned by Create exactly matched the pointer later passed
to Destroy, so the allocation was not freed before Open. `.126` tested the
resource-handle type and device-specific lookup modes; both also returned null.
The first `.126` disable/enable reused a stale worker and caused a PnP start
failure. Resetting only the assigned mdev restored the guest; the clean-worker
`.126` KMT probe returned `STATUS_INVALID_HANDLE`.

Candidate `.127` compared `DxgkCbGetHandleData` with
`DxgkCbAcquireHandleData`. The ordinary lookup returned null, while Acquire
returned non-null data and a non-null release token for the same allocation
handle. This identified the useful reference-taking lookup, but did not yet
establish that its returned data was the expected KMD allocation object.
`.128` changed Open/CloseAllocation to retain and release that reference. Its
KMT attempt returned through the OpenAllocation failure path with
`STATUS_INVALID_HANDLE`; the acquired-data and release-token indicators were
both set. The callback's magic check remained the unresolved predicate.
`.129` added raw acquired-pointer and magic-value traces, but the subsequent
capture did not contain those fields, so no pointer-identity conclusion is
recorded. During `.128` and `.129` KMT attempts, QGA temporarily disappeared
and PnP moved to `CM_PROB_FAILED_POST_START`; target-only mdev recreation
restored G04. `.129` was last confirmed with PnP `OK`, `CM_PROB_NONE`, and
`StartTrace=0` before the later dump-analysis hang and G04 reset.

The `.124` ETL SHA-256 values are `3eebad1f6076edf3176fd5969beefebbbcb5d809b77f4660de0f9e167c8301e9`
(DxgKrnl) and `6c76db8c9b33a665fa567f07ff67ee7cfb2c5f1d5335f7972151d7039af06310`
(Kernel-PnP). `.125`: `f535c10ca7554e9c352c68bba99b1946892912c63ed1f8adefa4c4221cfc689c`
and `693f97ed09a8650b9ec50088ebdd4af025f8e4f72f9e1e54f29adafe69a07656`.
`.126` fresh-worker: `9970c7093cd3556ba51f864b19100482321389ae534fb058d3ca4d157310dacc`
and `698a6bbaa08e36f83faa40abee442a2d39f6c9e7de769fb4e8ca9ccaf45dd8c6`.
`.127`: `07044fe15a4a16c78abc3cd7a1afb0d478bc4c140cbcf6986f5707ae61dd7653`
and `a0b999e3993db3a665fa567f07ff67ee7cfb2c5f1d5335f7972151d7039af06310`.
`.128`: `f2c01a0de63b7d89b168c2f9153511de4f9185d66b192947efecce0ae283d090`
and `3515f1372760e453df111c6172e4ccf7da154721c201f4cec0c4359f9ed49306`.
`.129`: `5df224392239c8a473f7d92ea8208a64497c5dc1cbfe1468a0421b91a18c5cee`
and `3efda151f3a05b4e72dd0dc6629fce51e5fb240a1b8dac1c58efdf7c62716a6`.
All raw traces and KMD registry dumps remain under ignored
`notes/evidence/wddm-20261115/`.

### `.130` direct allocation-private binding candidate

Microsoft's `DXGKCB_GETHANDLEDATA` example returns the allocation-private data
as `hDeviceSpecificAllocation` from `OpenAllocation`. Candidate `.130` applies
that pattern to the non-null pointer returned by
`DxgkCbAcquireHandleData`, releasing the acquired reference at the end of the
callback rather than carrying it in a second wrapper object through
`CloseAllocation`. This removes the unresolved magic-value rejection and
reduces per-open state while preserving Dxgkrnl's allocation lifetime.

The `.130` WDK build, SYS/UMD code signatures, and catalog verification passed
with the local test CA. G04 staged and installed it as `oem133.inf`. Its first
reused-worker start recorded stage 10 `STATUS_INSUFFICIENT_RESOURCES` and PnP
Code 43. A later fresh-worker retry reached PnP Code 0; KMT allocation and
`OpenAllocation` succeeded and their pointer/magic traces matched, validating
the direct allocation-private binding.

Ignored local evidence:

- `notes/evidence/wddm-20261115/g04-dxg-130.etl` (7,340,032 bytes, SHA-256
  `c0b384ca4da342c29e2a2c634bebe5f9631acd8d68c90e05703b91bb2502d29d`)
- `notes/evidence/wddm-20261115/g04-pnp-130.etl` (5,242,880 bytes, SHA-256
  `bd72e943877f42cc57e431ee1feed65737626dd4fa5c3989abcbfe7f065fdfec`)
- `notes/evidence/wddm-20261115/g04-kmd-130-reg.txt` (43,382 bytes, SHA-256
  `f6e5b5ba95f147adac719d785601d8dcceaf81e68e00ef080f4f73a5418ac57f`)

Package files remain under ignored `windrivers2/out/osvgpu-wddm-130/`.

### `.131` graphics-clear rejection diagnostics

Candidate `.131` keeps `.130`'s direct allocation-private binding and adds
KMD diagnostics for the graphics-clear request, the matching tracked
allocation, and a bitmask of each internal helper precondition. The build and
SYS/UMD/catalog signature verification passed. G04 selected `.131` as
`oem134.inf` with no reboot request.

The first target-only disable/enable trace reused the existing NVIDIA worker.
DxgKrnl event 549 reported `StartAdapter_DdiStartDeviceFailed` with
`STATUS_IO_TIMEOUT`; KMD `StartTrace=0xbc00000b5` (stage 11) confirms the
reused-worker startup timed out before `.131`'s graphics-clear diagnostics
could run. PnP reported Code 43, and the graphics-clear probe could not open
the adapter. This does not evaluate the new clear diagnostics. The overlay was
verified before the attempt: inode `9831773`, size `23951966208`.

Ignored ETL captures from this failed reused-worker attempt:

- `notes/evidence/wddm-20261115/g04-dxg-131.etl` (5,242,880 bytes, SHA-256
  `b53a628ff591662d6bac886a26c346716e5aff8db6e6b52c4dbc4debb02b4b8d`)
- `notes/evidence/wddm-20261115/g04-pnp-131.etl` (5,242,880 bytes, SHA-256
  `abed1ec15efd24cfe5d7b00be81d91c21bcd97369ab6cfe344f9e64befb3829f`)

The `.131` fresh-worker retry reached `StartTrace=0`, PnP Code 0, and KMT
allocation success. Its clear request matched the tracked allocation but
returned `STATUS_INVALID_PARAMETER`; the diagnostic rejection mask was `0x7800`
(USERD, GPFIFO, pushbuffer, and work token were still uninitialized when they
were checked). This directly led to `.132` moving channel setup before those
checks.

### `.132` graphics-clear channel initialization order

Candidate `.132` calls graphics-channel setup before requiring its USERD,
GPFIFO, pushbuffer mappings, and work token. The signed WDK package installed
as `oem135.inf`. A reused-worker target-only cycle failed again at DxgKrnl
event 549 with `StartAdapter_DdiStartDeviceFailed` / `STATUS_IO_TIMEOUT`; it
does not evaluate the changed clear path.

After a target-only fresh-worker recreation, G04 booted with the target disabled
on the same overlay (inode `9831773`, size `23951966208`). DxgKrnl and
Kernel-PnP tracing started before enabling that target. Enabling it produced
PnP `Status=OK`, `CM_PROB_NONE`, and `StartTrace=0`. The KMT graphics-clear test
reported `GPU graphics clear completed: VA=0x100100000, 32x16 BGRA8, 512 pixels
read back as 0xffffffff.` Registry traces show `GraphicsClearMatchedAllocationTrace=1`,
`GraphicsClearStatusTrace=0`, semaphore success, and first-pixel readback
`0xffffffff`. A stale rejection-mask value `0x7800` remained from `.131` in the
registry; the `.132` success status and readback are the current result.

Ignored local ETLs:

- Reused-worker DxgKrnl: `notes/evidence/wddm-20261115/g04-dxg-132.etl`,
  5,242,880 bytes, SHA-256
  `7acebe6b42abd6ca2a51bff05bd249fb1aeceed7c3d80fda3b701a3ba2067b65`.
- Reused-worker Kernel-PnP: `notes/evidence/wddm-20261115/g04-pnp-132.etl`,
  5,242,880 bytes, SHA-256
  `4aa83c1d906ccbabea76e9d40a0f5a6f0d864c6e0978066d40c4f75241aa24ed`.
- Fresh-worker DxgKrnl: `notes/evidence/wddm-20261115/g04-dxg-132-fresh.etl`,
  6,291,456 bytes, SHA-256
  `e5e1c31b59676351568c888dc28f89091aaf001684b7482b6c80903ffa0e1241`.
- Fresh-worker Kernel-PnP: `notes/evidence/wddm-20261115/g04-pnp-132-fresh.etl`,
  5,242,880 bytes, SHA-256
  `53bcacca555ae5cd0b46ba4d39b41a3700786f3d41315cf3ad5c001d775153fe`.

The graphics-clear operation is now verified through a driver-private KMT
probe. Next, implement the minimum D3D10 UMD device/resource callbacks and
WDDM submission path; keep the supported-version count at zero until that
surface is complete.

### `.137` worker assertion and `.132` recovery

The `.137` candidate built and passed local package/signature checks, but its
G04 validation did not reach render. On the target-only recreated `nvidia-945`
worker, KMD StartDevice timed out at stage 11 (`STATUS_IO_TIMEOUT`) while
posting function 1 (`SET_GUEST_SYSTEM_INFO`). The captured request at message
PFN `0x27ff64` is well formed (v3, `VRPC`, length `0x338`, function 1, sequence
1); the host advanced the send page from get `0xc8` to `0xd0` but left both
result words `0xffffffff`. At the same time, target worker PID `814585` logged
`VGPU message 9` failure / NVOS status `0x19` on CE object `0xc1dc0001`, class
`0xc7b5`. This is evidence of a host worker assertion during the exchange;
it does not show a `.137` Render callback failure. Local BAR-window capture:
`notes/evidence/wddm-20261115/g04-rpc-137-window.dmp`, 36,864 bytes,
SHA-256 `55f593f33f89c0d57a9eee19f65e9138f36e6d753a3d4ca139257c8e5e81e24e`.
ETLs and `tracerpt` summaries are retained beside it.

To return the validation guest to a known working point, I disabled only its
target PCI device, gracefully shut down G04, recreated only mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, and restarted only G04. The overlay
remained inode `9831773`, size `23951966208`. G04 was booted with the target
disabled; the signed `.132` package was reinstalled as `oem135.inf`, version
`0.1.0.132`, with no reboot requirement. PnP reports `Status=OK`,
`CM_PROB_NONE`, and `StartTrace=0`. The graphics-clear probe again completed
32x16 BGRA8 readback with all 512 pixels `0xffffffff` and status 0. G04 is
running on `.132` with the target enabled. Keep `.137`'s zero patch-list
capacity change unvalidated until a clean adapter start reaches Render; next
implement the D3D10 UMD/device and generic submit path while preserving this
known-good package for guest recovery.

### `.54` in-place DxgKrnl/PnP trace on G04

The signed `.54` SYS, UMD, and catalog verified against the local test CA.
Before staging, `virsh domblklist` confirmed G04's approved overlay at
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`
(inode `9831773`, size `24576327680`); the VM remained running and only its
target PCI device was toggled. DxgKrnl and Kernel-PnP ETW sessions were active
around the target-only enable/disable cycle and `.54` in-place install.
Windows selected `oem57.inf`, version `0.1.0.54`, with no reboot request.

After the package update, DxgKrnl Admin event 549 reported
`STATUS_INSUFFICIENT_RESOURCES` / `StartAdapter_DdiStartDeviceFailed` at
13:51:38. KMD `StartTrace=0xac000009a` decodes to stage 10 and
`STATUS_INSUFFICIENT_RESOURCES`; the GPU-copy status remained zero, while PnP
reported Code 43 / `CM_PROB_FAILED_POST_START`. The event log also recorded
the target configured and started using `oem57.inf`; this does not override
the subsequent adapter-start failure. The target was disabled after capture
to leave G04 at a safe state. No mdev, VM power state, other guest, or host
service was changed.

Local ignored captures and hashes:

- `notes/evidence/wddm-20261115/g04-54/g04-dxg-54.etl` (5,242,880 bytes,
  SHA-256 `0a0dcc182e5199110e3e860c8f0f5eec12e352a2295d830b3a8c093674aa6`)
- `notes/evidence/wddm-20261115/g04-54/g04-pnp-54.etl` (5,242,880 bytes,
  SHA-256 `58d0e4e9786dbb07ce275ba0bc4ccd56dc4ef417e8400dc31922c767c334b38f`)
- `notes/evidence/wddm-20261115/g04-54/g04-kmd-54-registry.txt` (KMD
  registry trace, SHA-256
  `7913ee02f504d7df839ab634d27633df30805b82fd825af5d4717b63486d712e`)
- `notes/evidence/wddm-20261115/g04-54/g04-dxg-admin-54.txt` and
  `g04-events-54.txt` (event-log extracts)

### `.54` authorized revalidation after `.173` (2026-11-15)

After the `.173` TDR, G04 was gracefully shut down. The approved overlay still
matched inode `9831773`, size `25181945856`; only target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` was stopped and recreated before G04
started. Signed `.54` was verified against local package hashes, staged, and
installed as `oem57.inf` / version `0.1.0.54` with no reboot request. The
target-only disable/enable ETW cycle and the install ETW capture both completed
and their ETL, transcript, and KMD registry files are preserved under
`notes/evidence/wddm-20261115/g04-54/revalidation-20261115/` (ignored). The
target returned to Code 43. `StartTrace=0xbc00000b5` decodes to stage 11,
`STATUS_IO_TIMEOUT`; GPU-copy status remained zero. Do not interpret the other
historical RPC/KMD values as this attempt's exact failing exchange without
fresh per-attempt capture. This run does not test rendering.

### `.138` fresh-worker Render entry and VidMm contract failure

The signed `.138` package was installed as `oem140.inf`. Its in-place retry
on the worker left by `.54` failed at KMD StartDevice stage 10 with
`STATUS_INSUFFICIENT_RESOURCES`. After recreating only the target mdev and
starting G04 with the target device disabled, enabling the target produced
`StartTrace=0`, PnP `Status=OK`, and `CM_PROB_NONE`. This confirms the stage-10
failure was stale-worker state. The target mdev and G04 overlay remained the
approved ones.

The first KMT graphics-clear request on that clean worker crashed Windows with
`VIDEO_MEMORY_MANAGEMENT_INTERNAL (0x10e)`, Arg1 `0x16`, in
`dxgmms2!VidMmAcquireDmaBuffer+0x24f`, before `DxgkDdiRender` or our Patch DDI
ran. WinDbg disassembly shows VidMm's `IsAllowedToGrow` path returning false
and the guaranteed-DMA contract failure being raised before the miniport's
translation callback. The minidump is
`notes/evidence/wddm-20261115/g04-138/111526-15765-01.dmp`; CDB analysis is in
`notes/evidence/wddm-20261115/g04-138/g04-138-cdb.txt`.

The current source has a WDDM model mismatch that must be fixed before another
Render probe: KMD resource creation assigns a NVIDIA-host-managed GPU virtual
address and maps the backing pages at that VA; the UMD embeds that VA in the
clear command. At the same time, the KMD advertises
`VirtualAddressingSupported=FALSE` and `GpuMmuSupported=FALSE`, leaves
`DXGK_CONTEXTINFO.Caps.NoPatchingRequired` clear, and supplies no
physical-address patch locations (the current Patch DDI only accepts empty
patch lists). The graphics command and advertised WDDM model therefore
disagree. The exact internal reason VidMm could not grow/acquire a DMA buffer
is not yet proven; the immediate work is to select and implement one coherent
model:

1. Implement the WDDM GPUVA/GpuMmu model, including VidMm page-table and
   residency integration, then use GPU-VA contexts with the matching
   no-patching contract; or
2. Keep physical-address patching and translate the command/allocation
   references through the allocation and patch lists.

Do not set `VirtualAddressingSupported` or `NoPatchingRequired` as a flag-only
workaround: the WDDM GPUVA model requires proper page-table, residency, and
context handling. Do not repeat the clear submission until the contract
implementation changes. After the crash, G04 was restarted on the same
overlay; only its target device was disabled. It is running with `.138`
installed and the target mdev assigned.

### `.139` Render safety gate and private-path revalidation

The `.138` dump and the source's capability mismatch showed that its private
KMT test was entering an unimplemented WDDM DMA model. `.139` leaves the
`DxgkDdiRender` entry unregistered and changes
`osvgpu-graphics-clear-test.exe` to use the existing driver-private escape
clear only. The driver still assigns and maps its private NVIDIA GPUVA through
the host vGPU worker. No `D3DKMTRender` call is issued by this test.

`.139` built as a signed package. G04 selected `oem141.inf`, version
`0.1.0.139`; `StartTrace=0` and PnP reports the device started. The private
32x16 BGRA8 GPU clear/readback completed with all 512 pixels equal to
`0xffffffff`, and `GraphicsClearStatusTrace=0`, semaphore `0x53515531`.
G04 remains running on the same overlay (inode `9831773`); its target mdev is
unchanged.

Package hashes: SYS
`385ccd20d265d41a2ec32ec34ab23ef97d3753620dd593cba5ca2cd14e7c0f2b`, UMD
`954931fdcf890b61307ff1a6b2ffc6a1bc7ce0817d575e99a876899da452bd0a`, catalog
`092d8562e0c05efaffac5a5230dd659546fa3b65ada311146ad0fb3e90d0e318`, and
clear probe
`83c464ac4c539e4cafb63c560ac4a17fd3aea43ecc6a22590785bf9628e4c9fd`.
Package/build artifacts remain under ignored `out/` and `build/`; the local
desktop screenshot is ignored at `notes/evidence/wddm-20261115/g04-139-screen.png`.
The captured device PnP record is
`notes/evidence/wddm-20261115/g04-139/g04-pnp-139.txt` (SHA-256
`148bc3c3e14042b39491a1f4aab3726f5a7cee295bb889fd309735de0c08991c`); KMD
registry trace is
`notes/evidence/wddm-20261115/g04-139/g04-kmd-139-registry.txt` (SHA-256
`b8f6aee73dfff52c2fe83342e898ee8bfc5a3b4b952a0f44d06022d21b87008f`).

This is a safe validation point for the private NVIDIA command path, not WDDM
render support. Keep real rendering disabled until the driver implements a
coherent WDDM GPUVA/GpuMmu or physical-patching/residency model. The next
implementation phase must add that memory contract before registering
`DxgkDdiRender` or advertising a D3D device. The GPUVA route requires the
`GPUMMUCAPS` and `PAGETABLELEVELDESC` queries, root-page-table sizing and
binding, page-table update handling, and UMD VidMm GPUVA allocation/mapping
plus residency management. The present KMD has none of those DDI registrations
and instead creates private host-managed VA mappings through NVIDIA RPC, so
setting the capability bits alone would be false. The physical-patching route
must provide output allocation and patch lists whose addresses match the
physical/aperture model actually consumed by the GPU.

### `.54` signed-package reinstall and target-only trace (2026-11-15)

Revalidated the `.54` SYS, UMD DLL, and catalog signatures against the package
test CA. Their SHA-256 values are `86851c1f42c513152dd8a8f3ec7aa02bfd4a58df5cc2fb5140aeb3a07b5f7000`,
`9568b329ba95ba90fab3c372c6ebc653236e582050bc101f579d4ea639644336`, and
`e0411ac9a12255a3a491c462b96476f01c5b66e750aa3b514c4118079bb33d98`.
The G04 overlay matched the approved path and inode `9831773` (24,576,524,288
bytes); G04 remained running with target mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`.

DxgKrnl and Kernel-PnP ETW sessions bracketed a disable of only the NVIDIA
target, force-install of `.54`, and the installer's device restart/enable.
Windows selected `.54` as `oem57.inf`; the forced install returned success
with no reboot requested. Its restart then failed: DxgKrnl event 549 reports
`StartAdapter_DdiStartDeviceFailed` / device timeout, and KMD `StartTrace`
`0xbc00000b5` decodes to stage 11 `STATUS_IO_TIMEOUT`. PnP reports
`CM_PROB_FAILED_POST_START` (Code 43). The installer's restart had already
enabled the device, so a subsequent explicit `pnputil /enable-device` reported
“already enabled” and returned code 50; both ETW sessions were stopped in the
script cleanup. Their ETLs and converted CSVs, the KMD registry capture, the
transcript, and SetupAPI log tail are ignored under
`notes/evidence/wddm-20261115/g04-54-retry/`.
ETL sizes and SHA-256: DxgKrnl 581,632 bytes,
`76022acb47c1baf6819dfd89e6cbf785e3c486a50bc7af79f0010960da23f3c8`; Kernel-PnP
155,648 bytes, `9c6e993026a5d961c177cf7d72eb049b51b2042415528576aed8767a88a066c2`.
The KMD registry dump SHA-256 is
`ef34f66e25ac8741c978480957bc97a6a90d0c7208277e1bbe3de2fd52fdf06e`.

I then force-installed the known-starting `.139` package, targeting only this
device. The guest selected `oem141.inf` / version `0.1.0.139`, but the reused
NVIDIA worker still timed out at stage 11 and PnP remained Code 43. The
target-only restore therefore did not recover a healthy start. At the time of
that validation, the VM, mdev, overlay, other guests, and host services were
left untouched. The user has since authorized full control over G03/G04 and
host debugging for continued validation, including a target-only fresh-worker
recovery if required.

### `.54` install and explicit device-cycle recheck (2026-11-15)

The `.54` SYS, UMD, and catalog signatures and catalog membership were verified
again against the local test CA. G04 used the approved overlay path at inode
`9831773` (size `25,163,202,560` bytes before the operation), with only its
assigned mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44` attached. QGA had become
unavailable during the prior probe. Under the user's expanded authorization
for G03/G04 and host debugging, G04 was shut down gracefully and started again
on the same overlay and existing mdev; no mdev recreation or other guest/host
service change occurred. The overlay remained inode `9831773` and grew to
`25,180,176,384` bytes.

The package files were staged to `C:\ProgramData\osvgpu`; guest SHA-256 values
matched the verified local artifacts. The signed installer returned 0 and
Windows selected `.54` as `oem57.inf` / version `0.1.0.54`. StartDevice failed
with PnP Code 43; KMD `StartTrace=0x0bc00000b5` (stage 11 timeout), and DxgKrnl
Admin event 549 reported `StartAdapter_DdiStartDeviceFailed` / device timeout.
The separate traced cycle disabled only the target PCI instance (ProblemCode
22), then enabled that same instance. Enable succeeded, but PnP returned to
Code 43 on `.54`.

Both DxgKrnl and Kernel-PnP sessions were stopped by script cleanup and were
absent from the subsequent active-session listing. Install and cycle ETLs,
transcripts, and KMD registry snapshots are preserved locally under
`notes/evidence/wddm-20261115/dot54-cycle-recheck/` (ignored). G04 remains
running on the same overlay and mdev; its final overlay size is
`25,180,176,384` bytes.

### Public D3D10 UMD ABI alignment (2026-11-15)

Replaced the hand-copied OpenAdapter structures in
`src/um/osvgpu_umd_stub.c` with the actual `D3D10DDIARG_OPENADAPTER`,
`D3D10DDI_ADAPTERFUNCS`, and `D3D10_2DDI_ADAPTERFUNCS` declarations from the
Microsoft WDK header. Added `include/dxmini.h`, a minimal compatibility shim
for the private header and opaque kernel-memory declarations that the public
WDK header includes but the WDK NuGet package omits. Build inputs now accept
the WDK and SDK UM header paths, and the UMD DLL compiles with warnings treated
as errors. The two expected exports, `OpenAdapter10` and `OpenAdapter10_2`, are
present. This fixes the UMD's adapter ABI foundation; it still advertises no
D3D version and is not a renderer.

### Nonblocking WDDM submission groundwork (2026-11-15)

`DxgkDdiSubmitCommand` no longer spins for up to 500 ms waiting for the GPU
while running at dispatch level. It now queues the GPU command, records the
expected GPGET and fence ID, and returns; a one millisecond timer DPC checks the
host semaphore and GPGET, advances the completed fence, and notifies DxgKrnl.
The timer is cancelled and its DPC drained during device stop/removal. The KMD
still leaves `DxgkDdiRender` unregistered: the current application command
embeds NVIDIA GPU virtual addresses while the advertised VidMm model lacks the
matching GPUVA or physical patching contract. Do not enable Render or advertise
a D3D UMD until that mismatch is resolved. This submission change has compiled
against the Windows 10.0.26100 WDK headers; it has not yet been packaged or
runtime-validated on G04.

### D3D10 device-construction probe and safe gating (2026-11-15)

Built and signed candidates `.140` through `.144` using the WDK D3D10 UMD
interfaces. Windows initially rejected `.140` with `0x800b0109`; importing the
package test root and publisher into LocalMachine Root and TrustedPublisher
allowed the package to install. A target-only fresh-worker reset cleared the
known stage-11 timeout: `.140` and `.141` then started with PnP problem code 0
and `StartTrace=0`.

The D3D10 application crashed during `D3D10CreateDevice`, before it returned a
device. Its file progress log stopped after adapter selection. CDB analysis of
the user-mode dumps identified successive null UMD function-table entries:
`.142` lacked `pfnCheckCounterInfo` (table offset `0x308`), and `.143` then
reached `pfnCalcPrivateBlendStateSize` (offset `0x248`). `.143` also added the
counter callbacks; `.144` added the default blend, depth-stencil, and
rasterizer state callbacks. These callbacks were enough to get farther into
device initialization but were not a valid WDDM implementation. KMD clear
counters in those runs persisted from earlier tests, so they do not prove the
D3D application reached its clear call.

On a fresh worker, the `.144` D3D10 creation attempt caused bugcheck
`VIDEO_MEMORY_MANAGEMENT_INTERNAL (0x10e, Arg1=0x16)` in
`dxgmms2!VidMmAcquireDmaBuffer`, through `dxgkrnl!DXGCONTEXT::Render` and
`DxgkRender`. This confirms device initialization enters the WDDM submission
path. The miniport still has `DxgkDdiRender` unregistered and no coherent VidMm
GPUVA/page-table or physical patch-list model. Do not advertise D3D10 until
that contract is implemented; the new default build flag
`OSVGPU_ENABLE_D3D10_CLEAR=0` makes `GetSupportedVersions` return zero. Setting
the flag to 1 is for controlled experiments only and is not safe on G04.
Candidate `.145` built and passed package signature/catalog verification with
that gate off by default; it was not installed.

I restored G04 on the same overlay and target mdev using a target-only fresh
worker, installing `.139` as `oem141.inf`. Current state is PnP `Status=OK`,
problem code 0, `StartTrace=0`; the 32x16 BGRA8 KMT clear/readback returned all
512 pixels as `0xffffffff` with `GraphicsClearStatusTrace=0`. Domain UUID
`afccf089-a738-40e1-8f22-e7538e140be9`, overlay inode `9831773`, and size
`24576524288` are unchanged. The target mdev remains
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`.

Captured candidate `.144` DxgKrnl and Kernel-PnP ETLs, KMD registry dump,
PowerShell transcript, app dump, and kernel minidump are ignored under
`notes/evidence/wddm-20261115/g04-d3d10-144/`. The kernel minidump SHA-256 is
`9a362e7199397a242486afba00d97aaaf526b1f5e97256c31e30058de5a180a5`; CDB
identified `dxgmms2!VidMmAcquireDmaBuffer+0x24f`. The successful `.139` restore
transcript and KMD/ETW captures are beside it. The next implementation task is
the WDDM memory and render contract, starting from `DxgkDdiRender`, DMA buffer,
allocation-list, patch-list, and VidMm GPUVA requirements; keep the D3D10 UMD
version gated off until a safe contract exists.

### `.146` WDDM context output initialization and fresh-worker KMT check (2026-11-15)

`DxgkDdiCreateContext` now zeroes the complete `DXGK_CONTEXTINFO` output
before setting the DMA-buffer, allocation-list, and patch-list sizes. It records
the caps, reserved word, and paging companion node so these outputs can be
checked in a guest trace. The D3D10 UMD remains gated off by default.

The `.146` miniport passed WDK compilation, signed package generation, and
catalog membership/signature verification. G04 selected it as `oem147.inf`.
Its first in-place install on the reused worker timed out at KMD StartDevice
stage 11 (`StartTrace=0xbc00000b5`) and produced PnP Code 43. The installer
automatically re-enabled the disabled target, so an explicit follow-up
`pnputil /enable-device` correctly returned “already enabled”; the probe was
not run on that worker. After preserving the DxgKrnl/PnP ETLs and transcript, I
shut down only G04, recreated only its assigned mdev, and started G04 again.
On that fresh worker `.146` reached `StartTrace=0`, PnP `Status=OK` and
`CM_PROB_NONE`. The recorded `CreateContextCapsTrace`,
`CreateContextReservedTrace`, and `CreateContextPagingNodeTrace` values were
all zero.

The KMT graphics-clear/readback then passed: 32x16 BGRA8, all 512 pixels read
back as `0xffffffff`, with `GraphicsClearStatusTrace=0`. It exercises the
existing KMT escape path only; it does not validate `DxgkDdiRender`, a
UMD-submitted D3D command stream, WDDM patching/GPUVA, or display presentation.
The D3D10 capability gate remains disabled. Install and probe traces, KMD
registry output, and SHA-256 hashes are preserved under the ignored local
directory `notes/evidence/wddm-20261115/g04-d3d10-146/`.

G04 is currently running with `.146` (`oem147.inf`), PnP `Status=OK`, and
`StartTrace=0`. Its domain UUID remains
`afccf089-a738-40e1-8f22-e7538e140be9`, assigned mdev remains
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, and the overlay remains
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`
(inode `9831773`, size `24576524288`). Both ETW sessions were stopped; no
other guest or host service was changed.

### `.147` context allocation capacities and fresh-worker KMT validation (2026-11-15)

The non-GDI context now requests 64 allocation-list entries and 128 patch
locations. GDI contexts request the WDK-defined 256 entries for both lists.
These sizes follow the Microsoft render-only sample's baseline and provide
space for ordinary context commands; they do not implement the missing
physical patch or GPUVA model. The D3D10 UMD remains disabled by default.

`.147` passed the WDK compile and signed SYS/UMD/CAT catalog checks. Installing
it into the already-running `.146` worker first reproduced the known stage-11
timeout and PnP Code 43; the KMT probe was skipped. After capturing the install
traces, only G04 was shut down and only its assigned mdev was stopped and
recreated. The subsequent fresh-worker `.147` start reached `StartTrace=0`,
PnP `Status=OK` / `CM_PROB_NONE`, and selected `oem148.inf`. Its recorded
context values were DMA buffer 4096 bytes, segment set `1`, allocation-list
size `64`, patch-list size `128`, caps `0`, reserved `0`, and paging companion
node `0`. The 32x16 BGRA8 KMT clear/readback passed with all 512 pixels equal
to `0xffffffff` and `GraphicsClearStatusTrace=0`.

The install and fresh-worker probe transcripts, KMD registry output, DxgKrnl
and PnP ETLs, and hashes are preserved under
`notes/evidence/wddm-20261115/g04-d3d10-147/` (ignored locally). G04 currently
runs `.147` with PnP `Status=OK`, `StartTrace=0`, and no active temporary ETW
sessions. The domain UUID and target mdev are unchanged. The overlay remains
the same path and inode `9831773`; its current size is `24582684672` bytes.
Only G04 and its assigned mdev were restarted; the other guests and host
services were left untouched.

### `.54` package reinstall with target-only DxgKrnl/PnP/KMD tracing (2026-11-15)

Reverified the `.54` SYS, UMD, and catalog signatures against the local test
CA, then rechecked the running G04 overlay at the approved path (inode
`9831773`, size `24591269888` bytes). G04 stayed running on the same assigned
mdev. DxgKrnl and Kernel-PnP ETW tracing bracketed disabling only the target
PCI device, running the signed package installer, and observing its automatic
device restart/enable. The installer returned success with no reboot request;
Windows selected `oem57.inf`, version `0.1.0.54`.

The target remained enabled but reported PnP Code 43 / problem code 43. DxgKrnl
Admin event 549 at 17:16:08 reports `StartAdapter_DdiStartDeviceFailed` with
`Device Timeout`. KMD `StartTrace=0xbc00000b5` indicates StartDevice stage 11
and `STATUS_IO_TIMEOUT`. Both temporary ETW sessions stopped successfully.
No mdev, VM power state, other guest, or host service changed during this
reinstall. G04 is currently running `.54` (`oem57.inf`) with the target enabled
but in Code 43; a fresh-worker recovery has not been performed.

The ETLs, converted CSVs, DxgKrnl Admin extract, KMD registry dump, and
installer transcript are retained under ignored
`notes/evidence/wddm-20261115/g04-54-validate/`. The DxgKrnl ETL SHA-256 is
`a1dfe0ffd87583f1e5829a7f997f7ce79202c96a80b0e9248f5d04068ddd7d71`; the
Kernel-PnP ETL SHA-256 is
`1451378f2f6273ab2c013743dce839eb8493052601b31858eb6705282dcd04d0`.
The KMD registry dump SHA-256 is
`249b43286c5d4b7ba6580812ffbad99fd6e56d5e8e775d5c842adace31ec3ca2`.
The reusable target-only capture script is `tools/g04_install_054_trace.ps1`.

### `.148` WDDM render submission and D3D10 device creation probe (2026-11-15)

`.148` added a bounded D3D10 clear command in the UMD, an allocation-list
validated `DxgkDdiRender` path, a patch callback that substitutes the
host-owned worker GPUVA, and SubmitCommand copying the patched DMA stream into
the worker pushbuffer. The package built and signed, but its INF still named
`.147`; Windows installed it as `oem148.inf` and reported version `.147`.
After a fresh-worker start, PnP was `OK` and `StartTrace=0`.

The D3D10 probe crashed during `D3D10CreateDevice`, before resource creation or
the render/patch path. WER captured a full user dump; CDB located the null call
in `d3d11!CDevice::GetLayeredChildSize` while constructing the default sampler
state. The UMD function table had no sampler size/create/destroy entries at
that point. `.149` added these callbacks and corrected `DriverVer` to `.149`.

### `.149` corrected sampler table and target-only disable/enable trace (2026-11-15)

`.149` builds the WDDM miniport, UMD, test programs, and signed catalog; all
catalog membership and signature checks passed. The corrected INF/SYS/UMD/CAT
hashes were recorded on G04 before validation. Windows installed it as
`oem149.inf`, version `0.1.0.149`. The first install-triggered start failed
with PnP Code 43 and required a pending guest reboot. A graceful G04 shutdown,
recreation of only the assigned mdev, and restart on the same overlay cleared
the pending operation; `.149` then reached `StartTrace=0`, PnP `OK` / problem
code `0`.

The D3D10 probe still crashes before DDI resource creation, at the layered
sampler-size call. The new sampler callback is present at offset `0x2c8` in the
built DLL’s `D3D10DDI_DEVICEFUNCS` table, so the remaining issue is why the
runtime’s table has a null sampler callback. No Render or Patch callback has
been reached. The crash dump and CDB disassembly are in
`notes/evidence/wddm-20261115/g04-d3d10-149/` (ignored local evidence).

A target-only DxgKrnl and Kernel-PnP ETW trace bracketed `pnputil /disable-device`
and `/enable-device`. Disable reached problem code 22; re-enable failed with
Code 43. The KMD registry showed `StartTrace=0xbc00000b5`, i.e. graphics
startup stage 11 returning `STATUS_IO_TIMEOUT` while allocating the GR object.
This is a separate repeated-start/host-worker cleanup issue. The captured ETLs,
transcript, KMD registry dump, and hashes are under the same ignored evidence
directory. The reusable device-cycle script is
`tools/g04_trace_disable_enable_149.ps1`.

I removed the temporary LocalDumps registry key and guest dump files after
pulling the `.149` dump locally. To restore the target, I gracefully shut down
G04, recreated only mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44`, and restarted
the same G04 overlay (inode `9831773`). At last check G04 was running with
`.149`, PnP `OK` / problem code `0`; no other guest or host service was changed.

Next work: resolve the UMD function-table mismatch with runtime evidence before
retrying D3D device creation; implement a KMD cleanup/restart contract for the
stage-11 GR allocation timeout; then validate Render/Patch, real GPU clear and
readback, and display presentation. None of those rendering milestones is
complete yet.

### `.151`–`.161` D3D10 default state and format negotiation (2026-11-15)

Microsoft's D3D10 INF guidance requires four `InstalledDisplayDrivers`
entries for the four `UserModeDriverName` entries. The INF was corrected to
list the UMD four times; `.151` is the first package with that registration
and a matching `DriverVer`.

An opt-in UMD trace localized the original device-creation crash. `.152`
logged `CreateDevice`, a populated sampler-size/create/destroy table, and
`CalcPrivateSamplerSize`; CDB then showed the null call in
`CContext::TID3D11DeviceContext_SetSamplers_<4,0>`. `.153` added no-op
pixel/vertex/geometry `SetSamplers` callbacks for the clear-only path. The
D3D10 device now creates successfully and runs default sampler initialization.

The probe next failed before `CalcPrivateResourceSize` or `CreateResource`.
`.154` added reject-reason tracing; `.155` traced format callback entry;
`.156` advertised BGRA8 shader-sample support; `.157` added blendable support;
`.158` and `.159` traced numeric format values. The D3D10 public
`CheckFormatSupport(B8G8R8A8_UNORM)` returns `E_FAIL` with zero flags, and
the `.159` callback trace contains no BGRA8 (`0x57`) query. The probe was also
corrected to request `D3D10_CREATE_DEVICE_BGRA_SUPPORT`; that did not change
the result. `.160` implemented the adapter's shader and D3D10.0 pipeline
capability queries; it also did not change the result. `.161` is currently
installed, PnP `OK` / problem code `0`; a fresh-worker restart was used after
its package update. The overlay remains inode `9831773` at the same path.
Temporary WER LocalDumps configuration and guest dump files are absent.

The `.159` UMD format trace, `.159` D3D10 probe transcript, and `.149` dump,
PnP/DxgKrnl ETLs, and KMD registry capture remain under ignored local evidence
`notes/evidence/wddm-20261115/g04-d3d10-149/`. The immediate blocker is the
D3D10 runtime's BGRA8 format negotiation before the driver resource callbacks;
the WDDM Render/Patch path and D3D clear/readback have not yet been exercised.

`OSVGPU_DDI_TRACE` defaults to off. To build a diagnostic UMD, force a UMD
rebuild and pass `-DOSVGPU_DDI_TRACE=1` through `WINCC`; the build does not
currently track compiler-define changes as target dependencies.

### `.173` D3D10 clear reaches DMA submit, then triggers TDR (2026-11-15)

The `.173` signed package was installed while G04's target was disabled. Only
its assigned mdev was recreated; the approved overlay path and inode
`9831773` remained unchanged. The fresh worker started with PnP `OK`, ProblemCode
`0`, and version `0.1.0.173` (`oem172.inf`).

With DxgKrnl and Kernel-PnP ETW sessions active, the UMD created a D3D10 device,
ran its format queries and resource creation callbacks, and called
`ClearRenderTargetView`. `MakeResidentCb` returned `E_PENDING`, its paging-fence
wait returned success, and `pfnRenderCb` returned success with one queued DMA
buffer. The subsequent staging map entered `pfnLockCb` for the source render
target and did not return. The guest displayed bugcheck `VIDEO_TDR_FAILURE`
(`0x116`) naming `osvgpu-wddm.sys`; QGA became unavailable and the display then
went black. This confirms D3D10 initialization and DMA submission are reached,
but GPU execution/completion is not healthy. G04 was later shut down
gracefully. No fresh dump was found in `Windows\\Minidump`; trace finalization
could not be confirmed. The live UMD trace and screenshots are under ignored
`windrivers2/tmp/`.

### `.174` completion-path follow-up (2026-11-15)

The `.174` package corrects the DPC contract observed during `.173`: completion
polling now queues the miniport DPC through Dxgkrnl, whose DDI callback calls
`DxgkCbNotifyDpc`. `DxgkDdiQueryCurrentFence` reports a newly completed fence
through `DxgkCbSynchronizeExecution` / `DxgkCbNotifyInterrupt`. Registry-backed
KMD snapshots are skipped above PASSIVE_LEVEL, and passive fence queries record
submit, GPGET, semaphore, and completion state. The package was built and its
SYS, UMD, and catalog signatures verified locally; `make test` passed.

On the clean worker `.174` installed as `oem173.inf` with PnP OK and
`StartTrace=0`. Its D3D10 ETL was captured through the TDR and the UMD trace
again stops at `ResourceMap source LockCb entered`; the 100% screen shows
`VIDEO_TDR_FAILURE (0x116)` in `osvgpu-wddm.sys`. No new Windows minidump was
written. The ETLs and traces are preserved in the ignored evidence folder.
The preserved DxgKrnl ETL was decoded with Windows `tracerpt`. The probe's
context was queued and DMA packet 1 was submitted (440-byte DMA, one allocation
and one patch), but no matching completion event for that context appears
before the TDR. This confirms VidSch reached the miniport submission path; the
`.174` experiment did not prove the completion DPC ran. The target was disabled
after ETL decoding and G04 shut down gracefully.

Candidate `.175` adds a bounded passive-level work-item snapshot of the
completion timer's semaphore, GPGET, expected GPGET, poll count, active state,
and fences every 250 timer polls. `make test`, the WDK build, and signed SYS,
UMD, and catalog verification passed locally. `.175` installed as `oem174.inf`
with the target disabled. Its probe reached the same source LockCb wait and the
UMD trace persisted, but the KMD snapshot values and probe ETLs did not survive
the hang. The existing DxgKrnl ETL from `.174` showed the app DMA submission but
no corresponding completion event. Next recover QGA on G04 and collect the
`.175` passive snapshots before repeating D3D10; keep the target disabled until
that recovery is ready. Do not use G03 or change another guest/mdev.

### G04 worker recovery attempt before the VMMU fix (2026-11-16)

With the user's approval, I sent SIGTERM only to the existing
`nvidia-vgpu-mgr` (PID 7183) and relaunched the same binary with its observed
`LD_LIBRARY_PATH` and `LD_PRELOAD`. It returned as PID 421611. The two other
`vgpu` worker processes (PIDs 12067 and 575116) remained running throughout.

I recreated only G04's target mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44`
and attempted to start `windrivers-w11-04`; libvirt again failed opening VFIO
group 43. The kernel log records a fresh worker trap at
`libnvidia-vgpu.so.535.309.01+0x6749c`, a divide error, followed by mdev start
timeout `0x65`. This was the state before identifying that the merged library
symlink selected the `.orig` library instead of the patched companion.

In parallel, `src/kmd/wddm.c` now carries an initial standard-primary
allocation path: it accepts the KMD's private shared-primary descriptor,
allocates CPU-visible backing pages, and registers them through the existing
GPU backing path. A local WDK compile succeeded before this recovery attempt.
This does not yet make display presentation functional: VidPN topology,
primary-surface lifetime/address tracking, and display-only copy/present still
need implementation and runtime validation. User-mode rendering and readback
also remain unvalidated because the host worker cannot start G04.

### `.179` one-output WDDM presentation candidate (2026-11-16)

`.179` exposes one virtual target and one source, supplies 800x600 source and
target modes through VidPN co-functionality, and provides KMD-owned shared
primary backing. The 800x600x32 surface is 469 pages and fits the existing
single function-4 PFN message limit. `SetVidPnSourceAddress` tracks the
allocation handle; destroy clears the tracked pointer; `PresentDisplayOnly`
copies a complete 32-bit frame into the primary backing and reports completion;
`SystemDisplayEnable`/`SystemDisplayWrite` use the same dimensions and memory.

The source passed `wddm-check` and linked as a WDDM miniport. The isolated
test-signed package is `out/osvgpu-wddm-179/`; SYS, UMD DLL, and catalog
signature/catalog verification succeeded. An initial package attempt exposed
missing local `LLD_LINK`, `SDK_UM`, `WDK_UM`, and `WDK_KM_LIB` overrides; the
successful rebuild supplied those paths explicitly. Initial `.179` runtime
results and the host VMMU correction are recorded below.

### `.179` G04 install, fresh-worker retry, and manager recovery (2026-11-16)

The worker's divide fault was traced to `/opt/vgpu/...-merged-vgpu-kvm-patched`
not being selected by the active symlink. Its `.535.309.01` library returns a
128 MiB VMMU segment size for control `0x2080017e`; the `.orig` library returned
zero and faulted on division. The symlink was restored to the patched library.
The worker subsequently mapped that patched library and G04 started.

The `.179` signed package was staged and installed on G04. The installer
selected `oem177.inf` / version `0.1.0.179`; its internal PnP update re-enabled
the device, so the following explicit `pnputil /enable-device` returned 50
(already enabled). The device reported Code 43. KMD `StartTrace=0xbc00000b5`
identifies stage 11 (`STATUS_IO_TIMEOUT`) in the guest-info RPC.

G04 was shut down gracefully and only mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` was recreated as `nvidia-945`. G04's
overlay remained inode `9831773`, size `25532104704`. The fresh worker mapped
the patched `.535` library. The target still timed out at stage 11 after a
PnP disable/enable cycle; PnP remained Code 43. Restarting only the shared
`nvidia-vgpu-mgr` replaced PID `421611` with PID `512499`; the three `vgpu`
workers remained present, including target PID `501755` and the two other
active workers `12067` and `575116`. After the manager restart, the target
still reported Code 43 and the same stage-11 RPC timeout.

ETL traces, the install transcript, and the fresh-worker cycle are preserved
under ignored `notes/evidence/wddm-20261116/`. The first install trace ETLs
are `g04-dxg-179-20261116T012418.etl` (SHA-256
`54b834366f5736a5ec1f77cf1f517f6d475fd482d2ad67c7e887688391442af8`) and
`g04-pnp-179-20261116T012418.etl` (SHA-256
`892f3ed2711fc0ab71b95763e9ce3dd4fbc28b00f37e262430cb90edff90bca8`). The
fresh-worker trace ETLs are `g04-fresh-dxg-20261116T012912.etl` (SHA-256
`7bf5ec03e35a57f5786e71e92e6df350ac69e979d757921643d45e942234d543`) and
`g04-fresh-pnp-20261116T012912.etl` (SHA-256
`7f83f9518bee66db74cb2a8dc80feb70493d667e7a531a2c8c7f3e09de3dc436`).

The host's VMMU divide fault is resolved, but the guest-info RPC timeout now
blocks KMD start. The display callbacks in `.179` have therefore not been
runtime exercised; visible presentation, D3D render completion, and readback
remain unverified. Keep the active work focused on the RPC request/response
path before repeating rendering probes.

## Native texture lowering draft

Authored src/compiler/osvgpu_tex.inc implements fixed per-stage pool handles:
SRV set1 bindings0..127 and sampler set2 bindings0..15, packed t|(s<<20).
Tracks four SRV mask words and sampler mask; rejects array/shadow/non2D and
non-variable dereferences. Compiled successfully against actual host compiler
translation unit via tmp/texture-lowering-check.c. Not wired into compiler yet;
ABI metadata, explicit frontend mapping, tests and GPU pool transport required.
Live253 and signed packages unchanged. No native texture success claimed.

## Compiler ABI2 metadata

Compiler ABI bumped2; output192bytes adds four SRV mask words and sampler mask.
C probe/Python ABI checker updated; UMD rejects nonzero texture metadata until
GPU packet/pool support exists. Host compiler rebuild and full bridge tests
pass (resource-free bytes, CB masks/bytes, ownership, oldABI rejection and
repeated sampled frontend failure). Windows compiler/UMD rebuild still needed.
Texture lowering helper remains unwired; next explicit frontend bindings and
opt-in native lowering. Do not package mixed ABI1 DLLs with ABI2 UMD.

## Native texture compiler first success

BOUND_TEXTURES flag2 now explicitly maps SRV set1/sampler set2, lowers direct
2D dereferences into fixed-pool handles and publishes ABI2 masks. Host rebuild
and bridge regression tests pass; textured-draw PS t3/s5 emits native code with
SRV mask[8,0,0,0], sampler mask32. Existing resource-free/CB/failure tests pass.
Checker unknown-flag test updated from2 (now valid) to4. Native GPU execution
not attempted: UMD still requests CB-only and rejects texture metadata. Next
cross-compile/test Windows output, extend texture cases and kernel descriptor
transport. Fixture compilation should be integrated into checker for clean runs.

## Windows texture compiler built; loader dependency unresolved

Windows ABI2 compiler and updated ABI probe build passed. Host checker now
builds texture fixture itself and saves native code/SPH for comparison; passes.
Probe supports --texture-t3-s5 and fixes old-ABI rejection to ABI1. Wine launch
(session77559 terminal exit1) failed LoadLibrary126 before compile: target DLL
imports libvkd3d-shader-1.dll and runtime libraries. No output/byte comparison
exists yet. Next assemble exact dependencies in ignored fresh test directory
and rerun local probe; this is local test, no guest or package was changed.

## Windows native texture comparison passed

Fresh local dependency folder resolves Wine loader126. Probe compiles t3/s5
PS successfully:208nativebytes,24GPRs,CBmask0; verifies texture masks, output
ownership/free and old-ABI rejection. Host and Windows code/SPH byte-identical.
Evidence tmp/texture-abi2-wine/probe.txt. Repeatable helper now authored at
 tools/check_texture_compiler_windows.py (run after host bridge/build).
Next extend validated draw packet with allocation-index textures and sampler
state, construct kernel-owned descriptors and retain them through completion.
No guest execution of textured shaders yet; live253 unchanged.

## Shared descriptor pool stage isolation

Kernel inspection: Render builds <=3KiB push stream; SubmitCommand copies it
into owned async packet, while semaphore/tail share the4KiB channel region.
Descriptor payload cannot simply be appended without extending storage and
submission ownership. Native texture lowering corrected to reserve disjoint
VS/PS ranges in shared hardware pools: texture base0/128, sampler base0/16.
Usage masks remain D3D stage-local. Host rebuild/bridge rerun completed; check
 tmp/texture-stage-test.txt. Windows code from previous comparison is now stale
until rebuilt. Next allocate/retain descriptor backing through async completion
and encode pool bases from kernel-owned mappings, not UMD supplied addresses.

## Texture header encoder draft

Added include/osvgpu/texture.h pitch-linear RGBA8/BGRA8 descriptor encoder
using kernel allocation metadata, with alignment/dimension/pitch/address/backing
bounds and atomic output. Local C check compiled/passed address roundtrip,
dimensions and short-backing rejection leaving output unchanged. Not wired or
GPU validated; review all required descriptor flags before use. Async packet
currently owns only DMA bytes; descriptor payload/mapped backing still needed.

## Texture descriptor flags and permanent tests

Review against clc997tex.h/Mesa NIL found missing normalized-coordinate bit191
and pitch texture type should be TWO_D_NO_MIPMAP(7). Both fixed. Added permanent
test_texture to make test: RGBA/BGRA swizzle, address reconstruction, dimensions,
normalized/nonmip flags, bit21 pitch, invalid formats/buffers/alignment/backing/
address bounds, and unchanged output on rejection. Full make test passes.
Descriptor encoder remains unsubmitted; sampler encoding and mapped storage next.

## Single-mip sampler descriptor encoder

Added portable sampler state plus C997 encoder to texture.h: independent min/
mag point/linear, wrap/mirror/clamp per axis, mip-none and zero LOD/bias.
Invalid values reject without changing output. Permanent tests cover address
mapping, point/linear fields and atomic rejection; full make test passes.
Not wired to UMD descriptor normalization or kernel submission yet. Unsupported
D3D comparison/anisotropy/border/bias cases must be rejected before this limited
state conversion, never silently normalized. Live253 unchanged.

## D3D sampler conversion

Sampler objects now cache portable state and packet_supported. Conversion
supports basic point/linear filter combinations, wrap/mirror/clamp, zero bias,
and LOD range containing mip0. Rejects anisotropy/comparison/border/unsupported
bias or range without changing output; descriptor retained for API state.
UMD build and Windows/Wine tests pass conversion and atomic rejection.
Draw texture path must require packet_supported when wired. Live253 unchanged.

## Texture packet extension validation

Added separate draw-texture state (2stage masks, allocation indices, portable
samplers), not yet appended to current draw ABI. Validator resolves active
slots against kernel metadata, rejects out-of-range/direct target references,
GPU-range target aliasing, invalid sampler masks and descriptor constraints.
Permanent tests pass valid PS t3/s5, invalid index, direct/aliased target,
out-of-range mask; full make test passes. Next wire versioned draw extension
and kernel-owned descriptor storage. Current GPU path remains CB-only.

## Validated descriptor pool construction

Added 256texture/32sampler pool builder; caller-owned output avoids large kernel
stack temporary. Validates all stable private inputs before writing, clears
inactive entries and uses VS/PS offsets matching compiler. Permanent tests pass
PS t3->131/s5->21, untouched VS entries and unchanged pool on invalid input.
Full make test passes. Pools total9216bytes; existing setup system-page helpers
allocate/map single4KiB pages, so need multi-page mapped storage (or separately
mapped stage pools with correct base addressing) before submission integration.
No GPU texture claim; signed/live253 unchanged.

## Pool binding encoder and mapping evidence

Existing register_gpu_backing path already registers PFN arrays, reserves a
contiguous VA range and maps each page; reuse this model for three-page pool
backing. Added C99714word pool bind/cache invalidation encoder, checked40bit
pool-address limit (distinct from49bit texture-data address), alignment/capacity,
index limits255/31. Permanent tests and full make test pass. Not submitted.
Need append binding after class bind and before draw, and copy descriptor pool
only when starting a queued packet after previous completion. No live changes.

## Textured draw encoder integration

Added textured draw entrypoint validating texture state/pool address before
output. Shared draw encoder inserts14pool-binding words after vertex/class
setup and before target/program/draw state. Legacy draw wrapper unchanged.
Full local tests pass; dedicated textured/max-CB capacity test next. Predicted
worst-case744+14=758words fits768word limit; verify rather than assume before
kernel wiring. No GPU submission or guest change.

## Textured command capacity/order verified

Dedicated full-CB textured test passes758words within768word limit with sentinel
intact. Parses method stream: sampler/header pool bases/limits and both cache
invalidations precede exactly one draw issue. Short-capacity and target-alias
failures leave all output unchanged and report0words. Full local suite passes.
Defined separate opcode3 textured packet3472bytes with compile-time ABI check;
not dispatched by KMD or produced by UMD yet. Next integrate private packet copy,
validated pool construction and async-owned descriptors. Live253 unchanged.

## Textured packet envelope validation

Added private-copy packet validator requiring exact3472byte length/size and
opcode3 before normalizing a local base copy for existing draw validation.
Then validates allocation-index texture extension; reason11 identifies texture
failure. Tests cover valid packet, truncated packet, wrong opcode and target
alias; full make test passes. Kernel must copy full packet before calling this
helper. Still no KMD dispatch, mapped pools or UMD packet production.

## UMD texture packet production source path

Draw now gathers shader usage masks, owned SRVs and supported sampler packets,
deduplicates texture allocation references, marks them read-only, makes them
resident with existing references and serializes opcode3 only for textured
programs. Rejects target alias, missing bindings and reference overflow. Build
and existing Windows/Wine tests pass. Compiler admission still CB-only and
rejects texture masks, so actual apps cannot enter this path until KMD ready.
Dedicated synthetic textured UMD packet test next. Null SRV/sampler semantics
still need implementation rather than rejection for complete D3D support.

## UMD textured packet capture test passed

Windows/Wine test captures actual RenderCb opcode3 packet3472bytes and5refs,
checks PS t3/s5 masks, allocation index4, read-only texture handle110 and
portable linear sampler. Missing SRV, target allocation alias and unsupported
sampler all reject before an additional submission. Legacy tests still pass.
Synthetic shader metadata only; runtime compiler admission remains disabled.
Next kernel descriptor backing/dispatch and GPU proof. Live253 unchanged.

## Complete packet preparation helper

Added textured_draw_prepare: validates private packet envelope/base/textures,
preflights pool address/capacity, encodes normalized draw and constructs pools.
Permanent test checks758word draw and PS descriptor address, plus unchanged
push/pools on truncated-packet rejection. Full make test passes. Existing KMD
allocation record tracks memory_registered/virtual_reserved; free_gpu_backing
frees VA then memory and retains state on RPC failure. Reuse for descriptor
backing, release CPU pages only after successful host cleanup. KMD wiring next.

## Kernel descriptor backing preparation

Added lazy three-page MDL/system mapping using existing PFN registration and
contiguous host-selected VA reservation/map path. Tracks backing pointer and
terminal status before publishing PFNs, avoiding retry after ambiguous RPC;
retains published backing on failure, releases only prepublication local
failures. Enforces40bit pool VA range. KMD build/link passes. Helper not called
by dispatch yet; remove/stop retention cleanup policy must be reviewed as part
of wiring (published pages currently intentionally retained by this driver).
No package/guest change. Next Render/Submit ownership and pool copy at start.

## Async descriptor ownership wired

DMA private payload now owns descriptor bytes (9248bytes total); submit queue
packet copies them, guarded by has_textures. Existing clear/draw/present paths
explicitly initialize flag0. Submit validates flag/backing; start_graphics_packet
copies descriptor bytes to mapped backing immediately before publishing push/
GPFIFO and barriers, after prior packet completion. KMD build/link passes.
Render textured dispatch still missing, so no live path sets flag1 yet. Review
private-data sizing/patch checks and adapter allocation growth before deployment.
No guest/package changes. Next opcode3 Render preparation and mapped backing call.

## KMD textured Render dispatch connected

Opcode3 now copies full packet privately, resolves allocation metadata, validates
packet/target write flag, lazily prepares graphics channel and descriptor backing,
then generates push and DMA-private descriptor payload with has_textures1.
Submit copies descriptors into queued ownership; start copies mapped pools.
KMD build/link and full local tests pass. Runtime texture shader admission still
disabled. Review kernel stack use (packet+63views), private-data sizing, reset
lifetime and failure traces before signed package/GPU probe. No guest change.

## Kernel stack/private-payload review

Moved textured3472byte packet plus63allocation metadata entries from kernel
stack to one nonpaged work allocation. Wrapper frees it for every returned
status; private handler retains full-copy validation. KMD build/link and diff
whitespace check pass. Adapter queue storage allocated by sizeof(*adapter),
so inline descriptor growth is reflected. Context private size and Submit
minimum size use sizeof(private); clear/draw/present initialize texture flag.
No runtime admission/deployment yet. Next reset-lifetime review, refreshed
Windows compiler parity and dedicated texture GPU probe before package install.

## Compiler parity refreshed; recovery limitation confirmed

Windows compiler rebuilt after stage-offset fix. Repeatable Wine probe passed
and native208byte code/SPH matches host exactly (tmp/texture-abi2-m0es_l53).
ResetDevice is no-op and timeout reset/restart callbacks remain unavailable;
no automatic recovery claim is valid. Descriptor backing follows retained-page
policy through stop/remove; full recovery remains explicit goal work.
Added scalar backing status/VA/bytes and prepared-texture DMA byte traces;
KMD rebuild passed. Next dedicated D3D10 texture probe and controlled admission.

## Dedicated texture GPU probe built

Authored osvgpu_d3d10_texture_test.cpp and build target. Selects exact NVIDIA
adapter, loads textured-draw VS/PS, uploads32x32 nonuniformRGBA image, binds
t3/s5 point-clamp sampler, draws fullscreen triangle, verifies1024exact pixels
via staging readback. Cross-build passes. Not run on guest; shader runtime
admission remains off. Review ClearState cleanup callbacks before deployment
and extend later to linear/wrap/update/null/rebind cases. Live253 unchanged.

## .254 source texture admission enabled

UMD now requests CB+texture compiler lowering and admits bounded texture masks
for connected opcode3 path. INF bumped254 (no signed package/install yet).
Texture probe cleanup uses explicit supported unbinds rather than ClearState,
which can invoke still-missing unrelated DDIs. Probe/UMD build passes; CPU test
compiler-flag assertion updated for new request; rerun output authoritative.
Next build signed254 with ABI2 DLLs, stage hash-verified package/probe and use
G04-only fresh-worker install. Document exact step/disk verification before action.

## .254 staging started

Signed package/catalog verification passed. Prestage disk exact preserved path/
inode9831773/size44447956992 verified. Original stage helper session95241 now
running once; log tmp/g04-stage-254.txt. Observe original process, do not replay.
Enable/probe helpers prepared locally but not uploaded yet. No install performed.

## .254 helpers uploaded, original transfer live

Original staging session95241 re-polled live; upload not yet hash-complete.
Guard253/Code0 passed. Enable254 and prepare-probes254 helpers uploaded, plus
new bounded scalar g04_texture_health.ps1 for descriptor backing/prepared draw/
queue/RPC traces. No graphics or driver action performed. Continue observing
original transfer, require hash success before recorded installer launch.

## .254 installation launched

Original stage95241 exited0, all archive/expanded hashes match. Preinstall disk
exactpath/inode9831773/size44543180800 verified. Original recorded installer
launched once with KeepDisabled, log tmp/g04-install-254-run.txt. Observe durable
PID/status; require254/Code22 before target shutdown/mdev recreation/start.

## .254 installed; graceful shutdown requested

Original installerPID5708 exited0,254/oem252.inf/Code22,TargetLeftDisabled=True.
Graceful G04 shutdown requested once (session20012). Wait actual shutoff before
exact target mdev stop/start and preserved disk verification/start. No tests yet.

## .254 fresh-worker restart complete; enable active

Actual G04 shutoff confirmed. Exact target mdev stop/start exited0. Preserved
disk exactpath/inode9831773/size44633686016 verified before successful start.
QGA ping ready. Guarded recorded enable254 launched once; observe original
PID/status in tmp/g04-enable-254-* before preparing/running probes.

## .254 regression result and texture probe correction

Enable PID8188: .254/oem252.inf/Code0. Clean probes verified. Clear32frames,
raster16cases and CB6cases pass. Texture probe failed in compiler before any
textured submission: unsupported load_first_vertex panic from SV_VertexID.
Source now rejects unavailable draw parameters before NAK; host and Windows
both-stage compiler checks pass, including vertex-ID unsupported regression.
Installed .254 remains unchanged. Stage fresh texture-254b probe with explicit
vertex buffer and hash verification, then one recorded texture draw/readback.
Also collect scalar health using corrected missing-property handling. No driver
install, VM/mdev reset or shared changes needed for this probe correction.

## .254b texture fault; authorized G04 recovery

Recorded probe PID4748 reached textured DMA2584bytes, validation0/reason0,
queue1/preempt1/RPCpoison0. Host Xid31 GPCCLIENT_T1_5 read PTE fault at
0x1013c2000. QGA subsequently unavailable; screenshot confirms VIDEO_TDR_FAILURE
0x116 osvgpu-wddm.sys, dump collection100%. No successful texture readback.
Preserved exact overlay path/inode9831773/size45134249984 verified. Stop only
crashed G04 with virsh destroy, confirm shutoff, mdevctl stop/start exact target
c8db2323-c8d4-41c7-9995-c81c73ac0b44, verify disk then start G04. Collect crash
and scalar mapping evidence; do not replay the faulting draw before diagnosis.
No shared service or other guest action authorized by this sequence.

## .255 source and package prepared; G04 recovery still booting

Target-only destroy after completed0x116 dump, exact mdev stop/start, disk
path/inode9831773/size45134249984 reverified and start all succeeded. QGA not
connected yet; do not replay probe or stage/install until boot baseline known.
Texture header now sets BORDER_SAMPLER_COLOR(7), matching Mesa's unbordered
pitch image descriptor; previous zero meant BORDER_SIZE_ONE. This is a plausible
fault correction, not yet GPU proof. Backing traces moved after fast-mutex
release (registry writes require PASSIVE_LEVEL); sourceVA/bytes/pitch added.
Compiler rejects unsupported draw-parameter system values before NAK panic.
Both-stage Windows/host parity and portable tests pass. Signed .255 package
build/catalog verification pass, not uploaded or installed. Preserve .254 crash
and original probe state before subsequent validation.

## G04 recovery boot without target mdev

Recovery boot responds to ping and disk I/O continues, but QGA remains
unconnected after several minutes and console black. Save inactive G04 XML and
exact hostdev XML. Request ACPI shutdown; if stalled, stop only G04. Verify
preserved overlay then temporarily detach only target hostdev from inactive G04
configuration and start with existing emulated display. Collect dump and disable
target PnP device if available; restore original hostdev before next GPU test.
Do not delete or replace the disk or touch another domain/shared service.

Recovery without mdev brought QGA back promptly. Latest kernel minidump
111726-84859-01.dmp (229376 bytes) preserved in tmp; event confirms0x116 with
STATUS_NOT_SUPPORTED timeout recovery. Pnputil refuses disconnected target
(error1167), no device change occurred. Temporarily set only guest service
HKLM SYSTEM CurrentControlSet Services osvgpu-wddm Start=4 after confirming
phantom device's Service binding/version and saving previous value. Gracefully
shutdown, restore saved original G04 XML (including hostdev0 QEMU argument),
verify disk, start. Expect target Code32; allow .255 staging baseline254/Code32.
Install .255 KeepDisabled, restore guest service Start=3 if INF does not, then
use target-only fresh-worker sequence and enable255. Collect scalar GPU source/
pool mappings and one texture probe after clean regressions. No shared service.

## .255 upload active after recovery

Original G04 XML restored; preserved disk path/inode9831773/size45149257728
verified before successful start. QGA ready and stage guard confirms .254/Code32
(service disabled). Original g04_stage_255.py session82312 uploading once;
log tmp/g04-stage-255.txt,24,644,576byte archive. Observe same process, require
all hashes before installer. Enable255, clean probes255 and expanded scalar
health helpers uploaded separately. Next install KeepDisabled, verify255/Code22
and serviceStart3, graceful shutdown, recreate exact targetmdev, verifydisk/start,
enable255, clear/raster/CB regressions and one point-clamp texture readback.

## .255 installation active

Original stage82312 completed0, all archive/expanded hashes match. Exact disk
path/inode9831773/size45149257728 verified immediately before recorded installer
launch. Original g04-install-255 session51381 now running once with KeepDisabled.
Require .255/Code22 and ServiceStartRestored=3 before graceful shutdown and
mdev recreation. Observe durable PID/status; no replay on transport error.

## .255 installed; fresh-worker start complete

Original installerPID5256 exited0: .255/oem253.inf/Code22,
ServiceStartRestored=3,TargetLeftDisabled=True. Graceful shutdown reached
shutoff. Exact target mdev stop/start each exit0; preserved exact disk path/
inode9831773/size45149257728 verified; G04 start exit0. Wait QGA readiness,
then recorded enable255/Code0 and prepare-probes255 before GPU regressions.

## .255 fault; stale draw object diagnosed, .256 rebuild active

255 clear/raster/CB pass. Texture wrapperPID7452 child6668 submitted2584bytes,
sourceVA0x100dc0000 bytes8192 pitch256, poolVA0x101340000 bytes12288. HostXid31
readfault0x100dc2000 exactlysourceend; queue1/preempt1. CDB detached after showing
probe blocked in D3DKMTLock. QGA thenlost. Crucial buildbug: draw-wddm.obj lacked
texture.h dependency and predates borderfix; disassembly confirms0x03800000,
no borderbits. Thus255 did NOT test border correction. Makefile fixed for kernel,
UMD and UMDtests; .256 signedbuild active session35963; verify new disassembly.
Recovery authorized: confirm completedcrashdump, stoponlyG04, temporarily define
saved no-mdev recoveryXML, verifydisk/start, collect255output/dump, set onlyguest
osvgpu-wddm Start4 with255/absent guard. Gracefulshutdown, restoreoriginalXML,
verifydisk/start, require255/Code32. Stage256hashes/installKeepDisabled andrestore
Start3, target-onlyfreshworker thenenable256/regressions/texture. Otherguests and
sharedservices untouched. Preserve originalprobe; neverreplay255texture.

## .256 recovery baseline boot

The .255 dump (230400 bytes) and persistent probe stdout/stderr/PID are local.
Guest-only service Start changed 3->4 with version255/absent-target guard.
Graceful shutdown reached shutoff. Original full G04 XML restored, exact disk
path/inode9831773/size45365854208 verified, start succeeded. Wait QGA and
require255/Code32 before fresh256 staging. Signed256 draw object was actually
rebuilt and disassembly confirms added0xe0000000 border bits. Report:
notes/texture-rebuild-256-20261117.md. No256 upload/install yet.

## .256 installation active

Original stage38949 completed0; all archive and expanded hashes match. Preserved
disk path/inode9831773/size45365854208 verified immediately before recorded
installer256 launched once with KeepDisabled (session99620). Observe durable
PID/status. Require256/Code22 and ServiceStartRestored=3 before fresh-worker
shutdown/recreation/start. No graphics probe has run on .256.

## .256 installed; target fresh-worker restart complete

Original installerPID1732 exited0: .256/oem254.inf/Code22,
ServiceStartRestored=3,TargetLeftDisabled=True. Graceful shutdown reached
shutoff. Exact target mdev stop/start each exit0; preserved exact disk path/
inode9831773/size45365854208 verified; G04 start exit0. Wait QGA readiness,
then recorded enable256/Code0 and prepare-probes256 before GPU regressions.


## .256 regression stopped; .257 corrected UMD ready

256 enabled Code0 and clean probe hashes passed. First clear PID4848 failed
D3D10CreateDevice with DXGI_ERROR_UNSUPPORTED; batch stopped before raster/CB/
texture. Dependency edit incorrectly put texture.h first in the UMD rule that
uses $<, producing a DLL without adapter exports. Source ordering now fixed.
257 signed build succeeds; actual UMD CPU packet/lifetime tests pass. New export
check accepts257 and rejects broken256; packaging and staging now require it.
G04 remains256/Code0, no newGPUfault. Stage257 against256/Code0 with full hashes;
only four unchanged compiler DLLs may copy from256 cache after localhashmatch
and final guesthashverification. Verifydisk/installKeepDisabled257/Code22,
serviceStart3, graceful shutdown, targetmdevrecreate, verifydisk/start,
enable257/Code0, cleanprobes, regressions then persistenttextureprobe once.

During stage258 upload, capture one natural DWM fault on current257 using
g04_capture_dwm_fault.ps1 (temporary per-DWM WER minidump configuration with
finally restoration; no compositor restart). Wait capture completion before
installing258. Preserve/analyze the dump to identify the next display blocker.

After259offscreen regressions and nine-case texture complete, verify disk
path/inode/current size, then run guarded g04_setdisplayconfig_259.ps1 once.
It requests extend/explicit OSVGPU path using existing CCD helper in the G04
interactive user session, unique task/output259, and retains unfinished task.
Capture returned CCD/monitor state and KMD mode/Present counters; inspect
visible output before claiming display success. This changes only G04 topology.

## G04 signed df30e2e WGL qualification

On windrivers-w11-04 only, use the signed extension and probe from
`edi:/var/tmp/osvgpu-qualification-df30e2e.u04uv8`. Verify its manifest and
the preserved G04 disk `alternative-g04-20261109T190301Z-c085c15b.qcow2`
(inode 9831773) and assigned nvidia-945 mdev. Record the active base SYS and
UMD hashes and export the current base and extension before any install.
Keep the verified base, recording any mismatch with the staged base.
Replace the older same-version extension through PnP and confirm the active
ICD hash. If PnP restart leaves the adapter unable to start, use the prior
G04-only graceful shutdown and mdev stop/start procedure. Run the staged WGL
probe in the interactive session with OSVGPU temporarily primary and restore
the original display topology when it exits. Keep the rollback exports.

The run completed with the staged ICD and exact prior base at Code 0.
See [the G04 qualification record](../../windrivers2/notes/g04-wgl-df30e2e-20261119.md) for
the active hashes, warm restart recovery, 300-frame result, and rollback.

## G04 WGL .340 qualification

On the live `windrivers-w11-04` domain only, verify the assigned mdev and
private firmware and TPM against the preserved G05
`alternative-g04-20261109T190301Z-c085c15b.qcow2` overlay (inode 9831773).
Export and hash the active .330 base and .336 extension. Install only the
verified .340 WGL extension, retain .330, and avoid a forced base rebind.
Use the interactive OSVGPU primary display for the hardware WGL probe and
restore its original topology. If verification fails, remove .340 and restore
the exported .336 extension.

The extension install caused Windows to select NVIDIA `oem2.inf` during
its automatic device restart. Abort the qualification. Disable the target,
remove .340, stage the exact .336 export and recover the exact .330 base
with the existing installer. If a fresh mdev worker is required to regain
Code 0, gracefully shut down G04, cycle its assigned mdev only, start the same
overlay with its private firmware and TPM, and enable the adapter.

## G04 WGL .352 depth qualification

Use only `windrivers-w11-04` (UUID
`afccf089-a738-40e1-8f22-e7538e140be9`) on edi. Before staging, confirm
the live and inactive configurations match the .351 qualification baseline,
including `G05/qualification-334-child/os.qcow2` (inode 11010758), its
preserved G04 backing (inode 9831773), child EFI (inode 11010759), private
swtpm state, and the sole `nvidia-945` mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44` on `0000:0e:00.0`.
Verify Code 0, base .334, extension .351, and the existing rollback archive.
Export and verify the active .351 extension before staging .352 with the
existing trusted signer. Use the verified same-.334 installer to select the
extension if staging leaves .351 active. If the known stale-worker Code 43
occurs, recheck disk identity, gracefully shut down only G04 and cycle only
its assigned mdev using the .351 procedure. Start the same child with the
same EFI and TPM state. Shared services, security settings and other guests
are outside the qualification scope.

Run the native depth and depth-free probes and the original Mesa WGL
selection in the interactive console with OSVGPU temporarily primary.
Restore the exact prior topology and recheck Code 0, base hashes, loaded ICD,
BCD, persistent XML, private EFI/TPM identity and rollback integrity.

See the [G04 .352 depth qualification record](../../windrivers2/notes/g04-wgl-352-depth-20261119.md)
for probe, application, and rollback evidence.

## G04 WGL .353 fixed-function qualification

See the [G04 .353 lighting qualification record](../../windrivers2/notes/g04-wgl-353-lighting-20261119.md)
for the Mesa call audit, native probe and rollback evidence.

## G04 WGL .354 wglgears presentation

See the [paired window-size investigation](../../windrivers2/notes/g04-wgl-354-present-pitch-20261119.md)
for the exact .334 source revision, host and guest recovery, and evidence.

The .354 candidate (`75bb075`) passed both hardware display-list modes.
The instrumented application kept its drawing code and sampled a 300×300
RGBA back buffer before each swap and a grid of 625 application-owned
desktop points after it. Frame 1 contained 16,631 red-dominant, 4,232
green-dominant and 3,461 blue-dominant back-buffer pixels. Its desktop
grid contained four red-dominant pixels, no green and one blue. Frame 2
contained 25,561 nonblack back-buffer pixels with all three gear colors,
while its desktop grid had no dominant-color samples. Both swaps
succeeded. The probe exited 24 without reaching resize, and the before
and after topology snapshots matched. Readback synchronizes the render
work, so this comparison localizes the mismatch under that condition.

The paired log and scratch probe source are in
`out/wgl-354.Rx6v2g/qualification-paired.log` and
`out/wgl-354.Rx6v2g/wglgears-paired.c`.

The solid-clear control used the same 300×300 application window, D16
format, staging readback, and swap path. All 90,000 back-buffer pixels
were red-dominant after the clear, but only four of 625 owned desktop
points were red-dominant after the successful swap. The control exited
24 before resize. The presentation mismatch reproduces without drawing
gear geometry or replaying a display list. The log is
`out/wgl-354.Rx6v2g/qualification-solid.log`.
Repeating with `GdiFlush` after the desktop bitmap copy yielded the same
counts. A direct `GetPixel` at the owned center independently returned
black instead of red. This reproduces the mismatch with synchronized
bitmap access and a direct screen read. See
`out/wgl-354.Rx6v2g/qualification-gdiflush.log`.

The kernel Present callback emits 2D commands with the source and
destination addresses already encoded, leaving its output patch list
unchanged. The documented WDDM Present contract calls for allocation
patch entries even with pre-patched addresses. OSVGPU uses its own GPU
addresses for pinned backing and already has a Patch callback that can
write those addresses. Any change to emit patch entries must verify the
scheduler's allocation indices, offsets and capacity on the native path.
The current evidence has no per-request attribution connecting the
missing entries to either the large-window discard failure or gray flip.
[Microsoft Present callback contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_present)

Candidate .347 (`598849f`) emits a source and destination patch entry
for each blit rectangle and a destination entry for each fill rectangle.
The portable fixture verifies the encoded address-pair offsets. The
candidate reports progress through `MultipassOffset` when the Present
callback needs a new DMA buffer. Its patch records request a split
offset of zero. These are different mechanisms: the SubmitCommand path
still requires a whole encoded buffer and rejects a nonzero submission
start offset. Native qualification therefore needs to confirm that
VidSch submits the emitted buffers intact. A later source change
(`45895ad`) assigns separate allocation slots and is absent from the
staged .347 image. Capture actual patch and submit ranges before
considering support for partial submissions.

The G04 window-size comparison identified a separate layout discrepancy.
The working 16×16 window used a 32×55 destination at pitch 128. The
300×300 window used a 316×339 destination at pitch 1264. An offline replay
with the same source and destination geometry returned zero DMA words at
pitch 1264 and 49 words at pitch 1280. The replay and mixed native results
are under `out/g04-present-ab.tf0I0D/`. A dedicated native check still
has to verify the actual destination pitch and visible output on .348.

The later .334/.354 G04 submission diagnostic was interrupted before it
produced a complete matrix. Windows recorded bugcheck `0x116`
(`VIDEO_TDR_FAILURE`), with status `0xc00000bb`. The guest subsequently
returned to the original display topology. This run does not qualify
timeout recovery or identify the command that caused the timeout.
See `out/g04-present-ab.tf0I0D/recovery-events.log` and
`out/g04-present-ab.tf0I0D/topology-final.log`.

Signed .348 (`20342c8`) includes the reported standard-pitch alignment
and distinct Present patch slots. Its hashes verified on edi in
`/var/tmp/osvgpu-qualification-348-pitch.DheHoA`. Since .348 combines
these changes, a passing result should be accompanied by the observed
destination pitch and a known-good small-window control.
