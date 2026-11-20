# G02 Tutorial07 back buffer and DISPLAY2

G02 .325 rendered the textured cube in the retained small FL10.1
Tutorial07 fixture. Round 14's 184×184 pre-Present NVIDIA staging
matched native Windows WARP at 32,528 of 33,856 RGB pixels exactly and
at every pixel within one code per channel, with equal 7,050-pixel
non-background masks. The fixture recreated its RTV, depth buffer and
viewport after ResizeBuffers and kept its square projection. With
background erase enabled the NVIDIA observer saw white at 40/40
post-resize positions. With erase suppressed it saw the initial frame at
40/40 positions, including 20 interior samples that differed from the
new staged frame. WARP matched the resized staging at all eight
observed positions on the same output. These are separate arms of the
round 14 workload. [Round 14 evidence](/tmp/vgpu-f296-batch/G02-round14-evidence/qualification.md)

Round 16 used a fresh swap chain and identical pose for each cell, with
a dimension-matched viewport and a fixed square projection. Its forward
and reverse staging files matched byte for byte at each size.
At widths 192 and 184 respectively the observer matched 80/80 and 0/80
owned reads at **each** of the two heights. Every owned 184-wide read was
black. The first foreground burst in each run had the same result. The
observer waits for the PID-bearing marker after staging and Present(1,0),
checks the HWND and DISPLAY2 mapping, uses ClientToScreen coordinates and
takes GetPixel from the screen DC at four cube and four background
positions. It takes five bursts and logs foreground separately from the
root HWND hit at each point. The observer's composite exit 14 includes
its all-bursts foreground gate, so use the owned RGB comparisons for
these results. This is desktop evidence at eight points. All eight apps
had successful Presents, staging maps and healthy exit. The common
768-byte stride is for staging. The installed .325 source revision and
the native presentation allocation pitches are unknown.
[Round 16 evidence](/mnt/data/G02-round16-evidence/qualification.md)

The ordinary .345 734×501 scene remains unresolved. The paired-placement
run returned 35 successful Presents on NVIDIA DISPLAY2 and 25 occluded
statuses on VGA DISPLAY1 with the same NVIDIA render LUID. Neither arm
took staging or desktop pixels. A separate DISPLAY2 capture returned
367,734 white pixels from the initial client and timed out before the
resized capture completed. Its stage was desktop GDI capture and it has
no corresponding back-buffer image. The two .345 192×192 discard-control
captures show the expected red and green solid frames, which calibrates
that geometry and path. The original .325 734×501 staging attempt logged
DrawIndexed, CopyResource and Flush, but timed out in Map. Use the small
.325 results only for their measured geometry and workload.
[.345 evidence](/mnt/data/g02-345-output/qualification.md) ·
[Full-size staging evidence](g02-tutorial07-readback-20261119.md)

## Sample path

The pinned sample uses 24 vertices with float3 POSITION at byte 0
(runtime supplies W=1 for the float4 VS input) and float2 TEXCOORD at
byte 12, stride 20, and 36 R16_UINT indices in a triangle list.
It builds a left-handed view from (0,3,-6) toward the origin and a
left-handed perspective with vertical FOV π/4, initial buffer aspect,
and near/far 0.01/100. The CPU transposes View, Projection and the
per-frame Y rotation before upload. VS row-vector multiplication
applies World b2, View b0, Projection b1 in order. The original
256×256 single-mip RGBA8 seafloor DDS reaches PS t0 through the DDS
loader. The PS samples with a linear wrap sampler at s0 and multiplies
by the animated tint in b2 at byte 64. The app clears an RGBA8 UNORM
RTV to MidnightBlue and the D24S8 depth view to 1, updates b2 and calls
DrawIndexed(36,0,0). The ordinary windowed single-buffer discard chain
then calls Present(0,0). The ordinary HWND resize retains the buffer,
projection and viewport, unlike the round 14 fixture. DXGI's occluded
status describes the Present path and does not establish render
completion. Window hit-testing only samples point ownership. Desktop
BitBlt with CAPTUREBLT observes the screen DC through GDI and
does not identify a compositor frame or physical scanout.
[Sample and shader identities](g02-tutorial07-offline-20261119.md)

## Full-size replay

The existing marked round51 collector is sufficient for pixel capture.
Build using the pinned SDK Samples and DirectXMath repositories, MinGW
and the retained round46/47/51 inputs. The builder verifies its retained
patches and headers and emits separate native and software executables.

```sh
windrivers2/tools/build_tutorial07_paired_capture.sh \
  /tmp/g02-sdk-344 /tmp/g02-dxmath-344 /mnt/data \
  /root/.t3/qualification-artifacts /var/tmp/tutorial07-collector-new
```

For a separately authorized native replay on an already qualified
candidate with NVIDIA DISPLAY2 active, run `native/paired-capture.exe
--nvidia --output-nvidia --readback` under an external watchdog in a
fresh directory with the built sample's original shader and DDS.
Retain unbuffered stdout as `app.stdout`, the exit or watchdog outcome as
`app.exit`, and the four BMPs. Keep the signed package and loaded module
identity, process and topology logs, and record any intervening window
or display changes. Use an unobstructed client. Retain incomplete output
as diagnostic evidence when an operation stalls. For a native software
control use `--warp --output-nvidia --readback` with the same geometry
and watchdog and inspect its source/client images and logged WARP
adapter identity separately. The strict native CLI below is scoped to
a matching NVIDIA render and display LUID.

The collector fixes the scene to t=0 and t=0.8 on either side of the
HWND resize. Each pair captures the live buffer via CopyResource, Flush
and bounded nonblocking Map before Present(0,0), then takes a full
client screen crop after Present and DwmFlush. It records the staging
identity, HWND and ownership on both sides of BitBlt. The new mode
checks that the recorded NVIDIA DISPLAY2 output and rendering adapter
LUIDs match and that both client rectangles lie on its HMONITOR. It
requires both complete successful pairs and preserves reported
occluded Present status on failed runs. Successful comparison means
the input was structurally valid. The measurements, including clear
pixel counts, distinct RGB, source mask motion, and fresh versus stale
stretch and crop errors, describe the outcome. The software tolerance
is not a native verdict. A clear-only source, black/white client, or
stale client remains reportable. Compare the source images to the
same-pose software reference before attributing a nonclear image to
correct texture rendering.

```sh
python3 -B windrivers2/tools/compare_tutorial07_paired_frames.py --native-display2 CAPTURE_DIR
python3 -B windrivers2/tools/compare_tutorial07_paired_frames.py \
  /root/.t3/qualification-artifacts/G01-round47/capture-a \
  /root/.t3/qualification-artifacts/G01-round47/capture-b
TMPDIR=/var/tmp python3 -B windrivers2/tests/test_tutorial07_paired_frames.py \
  /root/.t3/qualification-artifacts/G01-round47
```

The retained WineD3D/llvmpipe pairs agree exactly on all four RGB
images. The initial source and desktop match exactly. The two source
poses differ at 61,390 pixels. The resized desktop agrees with the
fresh stretch within one RGB code (MAE 0.027719), compared with
9.401874 for the fresh top-left crop and 15.145823 for the stale
stretch. Software occlusion is already covered by G01 rounds 59–61.
A between-samples cover left 4,140 white desktop pixels after it was
removed and all hit tests were again valid. A second Present recovered
the clean desktop on that Wine build. Its DwmFlush is a stub, and its
Present-only treatment reused still-resident discard contents. For a
native recovery control, redraw the same pose before another Present.
Keep a covered/previously covered software capture separate from the
unobstructed baseline. [Software occlusion evidence](/root/.t3/qualification-artifacts/G01-round61/qualification.md)

The candidate UMD harness exercises the Tutorial07 indexed draw state,
mock RenderCb, missing-t0 rejection and the Present/Blt callback
fixtures. The signed G02 round45/47 references check submitted
descriptors and texture residency with mocked runtime callbacks.
These tests do not rasterize the sample or observe native callback
selection. If the native pair fails at presentation, the existing
Present correlation fixture can bracket app-process callback selection.
Use request-correlated KMD geometry, pitch and completion evidence
before attributing the 184-wide result to the 2D encoder or making a
production correction. [Callback correlation](g02-tutorial07-present-correlation.md)
