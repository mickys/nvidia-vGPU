# G02 Tutorial07 rendering and desktop capture

## Completion and staging diagnostic

Apply `../tools/patches/tutorial07-render-readback.patch` to the pinned sample
listed below. Build with the SDK support files and link `shell32` for Windows
argument parsing. Run each case in its own working directory with the
original shader and DDS and an external process watchdog.

| Arguments in addition to the adapter selector | Work and success condition |
| --- | --- |
| None | Run the ordinary Present loop. Require window resize and both placement checks, preserve error precedence and the quit return code. |
| `--readback-clear` | Clear the same RGBA8 back buffer to MidnightBlue and require every pixel to be RGBA (25, 25, 112, 255). |
| `--readback` | Draw the original textured cube. Save the first frame and require both background and changed pixels. Inspect the image against the WARP cube reference. |

The diagnostic cases request FL10.1 first and exit before Present. Run the
clear calibration and cube as separate processes on each adapter. Match the
feature level, back-buffer size and format, and window placement. The clear
control calibrates the event, copy, map, row pitch, and color path on the
same back-buffer configuration without the cube draw.

`Render.Event` follows the clear or draw and must complete before the copy
is issued. `Copy.Event` follows the staging copy and must complete before
the first map. Each event uses an explicit Flush and non-flushing GetData
polls. The staging Map uses DO_NOT_WAIT. Each poll has its own 750 ms budget,
logs attempts and elapsed time, and checks for device removal on pending
results. A polling deadline returns `0x80070102` at the named stage and the
app exits 3 on a healthy device. The launcher watchdog covers calls that
might fail to return, including Flush and Map. A render-event deadline
leaves the draw's completion unconfirmed. A copy-event deadline after a
successful render event leaves the staging copy's completion unconfirmed.
A Map deadline after both events completed isolates the observed wait to
staging access after reported command completion.

The pixel check detects a clear-only cube frame or a missing clear
background. A passing check alone leaves texture correctness and desktop
visibility unverified. The diagnostic bypasses Present, and the ordinary
path still performs its HWND resize with no ResizeBuffers call.

## Round 2 native results on the original VGA console

The guest ran the original .325 driver at Code 0 without a driver install,
reboot, live rebind, display-topology change, or desktop capture. The
hardware and software diagnostic windows used VGA DISPLAY1. This differs
from the archived NVIDIA staging run on NVIDIA DISPLAY2. The app watchdog
was 18 seconds.

| Case | Native result |
| --- | --- |
| WARP ordinary, FL11.1 | Exit 0 after 318 successful Presents, both placement checkpoints and resize to a 634×451 client. |
| WARP clear, FL10.1 | Exit 0 without Present. The render and copy events took 15 and 16 ms respectively. The first map succeeded, and all 367,734 pixels matched the clear color. |
| WARP cube, FL10.1 | Exit 0 without Present. The render and copy events took 16 and 15 ms respectively. The first map succeeded. The 734×501 image matched all 367,734 RGBA pixels of the archived WARP reference. |
| NVIDIA .325 clear, FL10.1 | Native exit `0xc0000005` after the clear and before the CreateQuery result was logged. No render event, copy, map, or image was observed. The health guard stopped the hardware sequence before the cube. |

The loaded NVIDIA SYS and UMD hashes matched the baseline listed below.
The loaded shader compiler SHA-256 was
`611588796f4712796dce0b6a372657c29e5e9687753a50a5c224af9625f69d28`.
The crash report recorded a fault offset of zero with an unknown module.
The experiment does not identify the faulting callback. The event path
requires a driver with verified D3D11 event-query support. The later source
adds query dispatch in `182fd80` and `742e5db`, and the .343 shared-texture
control in PLAN.md exercised a completed event. Exclude the .325 package
from further event-query runs. Round 2 leaves the cause of the earlier
NVIDIA staging timeout and visible NVIDIA cube output unresolved.

The audit verified the same boot, driver and security state, both
adapters at Code 0, 1280×800 VGA, unchanged live and inactive definitions,
private EFI and TPM, mdev and backing chain, and the parent powered off.
The test tasks and directories were removed. Windows recorded application
fault events and no System events or new kernel dumps. Full logs, pixel
comparison, launcher source and the earlier partial-log attempt are in
`/tmp/vgpu-f296-batch/G02-round2-evidence/`.

## Archived initial readback and desktop capture (4597145)

The staging variant copies the output of the first `DrawIndexed` from the
RGBA8 back buffer into an application-owned staging texture. It logs the
copy and flush, maps with `D3D11_MAP_FLAG_DO_NOT_WAIT` and a 750 ms retry
budget, and writes a pitch-aware BMP. The staging run exits before its first
Present. The ordinary presentation binary can run independently with no
staging synchronization. The desktop helper captures from a separate console
process and verifies the window PID, output, client dimensions and ownership
of nine points before and after BitBlt.

The patch applies to the matched sample at
`/mnt/data/g02-345-output/Tutorial07.cpp`, SHA-256
`4b5beccdbf4398759dee019ff6cce0bf966879b67c291590827d8152e2dae1fb`.
Use its sibling `placement.h`, the sample's original shader and DDS, and
the SDK sample support files from `/mnt/data/g02-344/`. The staging probe
requests feature level 10.1 first on both NVIDIA and WARP. The previous
window resize changes HWND client dimensions only. These probes exercise
no `ResizeBuffers` call.

The qualification used the existing .325 package (`oem3.inf`) on
`windrivers-w11-02-current-diag`, UUID
`b176ece4-ad80-4d0b-89ca-a30e72058c39`, with mdev
`d09191a1-9f2a-4b1e-aa85-1eb870637d73`. The unsuffixed parent remained
powered off. The running miniport SHA-256 was
`6ac8600a19a3d3fa6f10fef4cc90af101dd42d5a128aa76c9827911a6e14124d`.
The .325 Driver Store UMD SHA-256 was
`db7221402abc46927f6f52b5bd7c255e326ec9a384890b72b4496b77364ed5cf`.
No driver install, host reset, mdev cycle or guest security policy
change was needed.

The first temporary DISPLAY2 extension reached 800×600 to the right of
the original VGA console. The 192×192 discard control reached output
selection and timed out before logging a first frame or a native exit.
The first WARP staging attempt using the same launcher also timed out after
a partial placement line. The health scans recorded Code 0 and no new
graphics events or dumps. Both attempts restored VGA-only CCD successfully.

Draining stdout and stderr concurrently let the WARP staging binary finish.
The map succeeded in 16 ms on its second attempt. The saved 734×501 frame
contained 51,982 pixels outside the MidnightBlue background and 18,648
distinct RGB values. The center was RGB (94, 167, 65). The NVIDIA FL10.1
run selected the DISPLAY2 render LUID and reached the same `DrawIndexed`,
staging copy and flush. All 36 map attempts returned
`DXGI_ERROR_WAS_STILL_DRAWING` through the 750 ms deadline. Native and
wrapper exits were 3, device removal reason was `S_OK`, and no BMP was
written. NVIDIA cube pixels remain unknown.

The WARP presentation run used a separate executable with its HWND on
NVIDIA DISPLAY2. It returned `S_OK` for 301 Presents, resized the client,
and exited 0 with a healthy device. The independent desktop process
reached the screen capture call with all nine pre-resize ownership points
valid, then timed out. The post-resize invocation also timed out. Neither
produced a bitmap. The screen capture sequence can stall on DISPLAY2
with a WARP-rendered cube and successful Presents.

The bounded fallback used `GetPixel` from another process with the
192×192 NVIDIA FL10.1 discard control. The control presented both solid
frames with `S_OK`, reported a healthy device, and exited 0. Both desktop
samplers verified nine owned points and timed out on the first `GetPixel`.
There were no valid desktop samples. The guard stopped before the ordinary
NVIDIA Tutorial07 presentation pass. This run adds no visible cube result
on .325 and leaves the prior white .345 capture unresolved.

All temporary CCD extensions were applied without saving to the display
database. The run restored the original VGA-only 1280×800 topology and
.325 at Code 0 on the original boot. The evidence, including the WARP
staging BMP, native logs, media hashes, health checks and rollback audit,
is in `/tmp/vgpu-f296-batch/G02-evidence/`.
