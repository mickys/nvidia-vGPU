# Attached DirectComposition visibility boundary

The retained native D3D11 and ANGLE probes both isolate a hardware visibility
failure after application rendering. The native DirectComposition API calls
succeeded and the same attachment displayed both frames with WARP. The
retained captures do not identify a defect in the visual setup or a failing
driver operation.

## Native D3D11 on G01 .336

The matched run used 192×192 BGRA8 UNORM storage, an sRGB render-target view,
and two opaque clears. Every case read back the exact center RGBA values
`137,188,225,255` and `225,137,188,255` before Present. All ten Present,
device-status and DwmFlush checks returned S_OK.

An offline decode of the original 32-bit BMPs counted the full client
rectangle `[1584,1776) × [180,372)`, derived from the logged DISPLAY2
work area and probe size. Each row in the table summarizes two frames.

| Backend and chain | Correct desktop RGB pixels per frame | Client content |
| --- | ---: | --- |
| NVIDIA attached DirectComposition | 0/36,864 | 36,314 gray (240,240,240), 550 black |
| NVIDIA HWND flip sequential | 0/36,864 | Identical to NVIDIA DirectComposition |
| NVIDIA HWND blit discard | 36,864/36,864 | Expected solid color |
| WARP attached DirectComposition | 36,864/36,864 | Expected solid color |
| WARP HWND flip sequential | 36,864/36,864 | Expected solid color |

The twelve failed client crops across this archive and the later HWND-owned
sRGB/UNORM comparison have the same RGB bytes. In every crop the black pixels
are confined to client coordinates `x=1..150, y=3..15`. The shape and position
are consistent with fallback text from the STATIC window. The identical
HWND and DirectComposition crops give no evidence of a distinct black
composition frame or a partially clipped copy of the expected frame.
The later UNORM captures preserved the failure with alpha 255 and RGB
within one code value of the requested clear. The HWND-owned retest logged
ownership at all five interior points.

The native source requests two single-sample buffers, stretch scaling,
flip sequential, and premultiplied alpha for DirectComposition. It creates
the composition device with a null DXGI device argument. The logs report
S_OK for CreateSwapChainForComposition, DCompositionCreateDevice,
CreateTargetForHwnd (topmost visual layer), CreateVisual, SetContent (the
swap chain), SetRoot, Commit, and WaitForCommitCompletion. The probe keeps
these objects alive through both captures. There is no explicit clip,
transform, offset, or parent visual. The origin-aligned visual and the
192×192 chain fit the client, and the staged alpha of 255 makes the input
opaque under premultiplied blending. Commit completion confirms processing
of the visual transaction. The logs contain no consumer-side resource
identity or pixels.

The visible popup was centered in DISPLAY2's work area in the active
console, and NVIDIA DXGI output enumeration recorded `Attached=1` and
`WindowMonitor=1`. Neither chain creation restricted output. The WARP
composition and NVIDIA discard controls cover the same screen rectangle.
A composition chain routes through the HWND bound to the visual target,
so the monitor comparison uses that HWND and the desktop coordinates.
G03 .330 separately reproduced gray on both VGA DISPLAY1 and NVIDIA
DISPLAY2, with WARP composition working on both.

## Native ANGLE on G03 .348

The retained eight logs cover NVIDIA and WARP, DirectComposition and
ordinary HWND, and both readback orders on DISPLAY2. All 64 sampled GL
framebuffer pixels were exact RGBA with alpha 255. NVIDIA DirectComposition
matched 0/32 visible samples, NVIDIA ordinary HWND matched 28/32, and WARP
matched 32/32 on each path. All 32 swaps and DwmFlush calls passed. The four
fixed RGB values on NVIDIA DirectComposition were
`186,145,153`, `153,93,99`, `186,121,145`, `218,213,238` in sample order.
The same values appeared in the single NVIDIA ordinary HWND miss on the
initial frame and stayed fixed through every DirectComposition color
rotation. The ANGLE probe used a topmost popup with no class background
brush and checked WindowFromPoint at every sample. The samples are consistent
with unchanged underlying desktop content. There is no pre-attachment
capture to establish its identity.

The cached `7b27cb135562` Renderer11 and NativeWindow11Win32 sources map the
queried EGL attribute to the DirectComposition branch and the alpha-bearing
config to premultiplied alpha. That branch creates the DirectComposition
device with ANGLE's IDXGIDevice, creates the topmost target on the passed
HWND, and creates the two-buffer, stretch, flip-sequential composition
chain. It sets the chain as visual content and attaches the visual as the
root without an explicit clip or transform. Its commitChange method calls
Commit. The cached later `1f6526a566c2` SwapChain11 source calls commitChange
after the swap path. The retained exact-revision snapshot lacks SwapChain11,
and the EGL logs do not record the individual SetContent, SetRoot or Commit
results. The exact Win32 code discards those HRESULTs. This is a gap in
ANGLE attribution. The independent native D3D11 reproduction checks all
three results and reproduces the hardware-only failure. ANGLE's ordinary
HWND branch uses blit sequential with IDXGIFactory2, with a legacy blit
discard fallback. Its GL readback establishes framebuffer contents and
does not independently establish the contents of the chain consumed by DWM.

## Driver boundary

The tested .348 source disables segment DirectFlip and supplies an MPO3
callback for plane disable, rejecting enabled planes. It separately
advertises MMIO flip-on-vsync in that revision. The retained attachment
and visibility artifacts do not attribute the failing frame to a
hardware-plane or MMIO path. Changing these capabilities or accepting
enabled-plane calls would lack an observed failing call and verified
scanout behavior. DirectComposition visual attachment and desktop
composition can be exercised independently of hardware overlays.

The remaining boundary is the attached visual's content in the compositor.
A discriminating future capture would place a known-good opaque WARP chain
in a separate visible sibling visual on the same committed target, then
identify the hardware chain bound to the failing visual and sample its
first compositor-side copy or shader input. If the sibling displays,
the target, transaction and output routing are established for that
commit. Exact hardware input at that boundary would shift the investigation
to composition of that visual. Missing or stale input would bound it to
content binding, opening or consumption. The retained HWND flip observations
do not establish any of those outcomes for the attached visual.

## Offline evidence references

- G01 .336 `t3-9906eca7/windrivers2/build/g01-flip/{run.txt,pixels.zip}`.
  Archive SHA-256 `c9e08184c97e8d58e20347baeaf83d675212214dd8eb43411c0fdba3a183996b`.
- G01 .336 `t3-0f0c7f84/windrivers2/build/g01-presentation-controls/{run.txt,pixels.zip}`.
  Archive SHA-256 `1ce5b27ed95df5c0a6ab7d59587c7027ea6cbd0a170bea5e1a41156bc15`.
  The common failed RGB crop, packed in screen row order without padding,
  hashes to `35e1b3c9f1ee9f9d8d40098572c97116230566e449f35b396199ef7dfa176f14`.
- G03 .330 [native probe results](g03-d3d11-present-srgb-20261119.md).
- G03 .348 `/mnt/data/g03-angle-dcomp-348/` per-case logs and qualification
  report. Cached ANGLE sources under
  `/mnt/data/G03-round21-evidence/google/angle/`.
