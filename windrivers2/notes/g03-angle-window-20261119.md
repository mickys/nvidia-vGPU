# G03 native ANGLE D3D11 window surface

The probe creates its own 192×192 Win32 window on `DISPLAY2` and binds the
default OpenGL ES 3 framebuffer through `eglCreateWindowSurface`. It requests
ANGLE's D3D11 hardware or WARP device explicitly and checks the renderer
before drawing. Each frame rotates a four-color texture so that a stale
frame cannot satisfy the desktop comparison.

The first two frames call `eglSwapBuffers` without an explicit framebuffer
readback. The next two read four interior RGBA pixels before swapping. After
each swap, the probe calls `DwmFlush` and samples the corresponding desktop
RGB coordinates with GDI. It checks that the window owns each sample
point and gives the expected colors up to two seconds to appear. The RGB
samples use the inverse of the GL Y coordinate. The console launcher
bounds each native task to 105 seconds.

Build with `make -C windrivers2 build/osvgpu-angle-window-test.exe
ANGLE_INCLUDE=<ANGLE-compatible EGL/GLES include root>`. Place the x64
`libEGL.dll` and `libGLESv2.dll` next to the executable. Run the executable
once with `nvidia` and once with `warp` in the active G03 Windows console.
Both libraries came from Chrome for Testing 142.0.7444.175 and matched the
hashes recorded in the earlier G03 .344 qualification.

## Live result

The NVIDIA run selected device `10de:26b1` on driver `2026.11.19.344`
with the UMD loaded from the verified .344 Driver Store package. The
software runs selected Microsoft Basic Render Driver `1414:008c`.
All runs used ANGLE `2.1.26232` at `7b27cb135562`, GLES 3.0 and EGL 1.5
in console session 1. The window occupied (1584,204)–(1776,396) on
`DISPLAY2`.

| Backend | Framebuffer RGBA | Desktop RGB by frame | Process exit |
| --- | --- | --- | --- |
| NVIDIA .344 | 8/8 | 4/4, 4/4, 4/4, 4/4 | 0 |
| WARP | 8/8 | 4/4, 0/4, 4/4, 4/4 | 9 |
| WARP repeat | 8/8 | 4/4, 0/4, 4/4, 4/4 | 9 |

All 12 swaps and `DwmFlush` calls reported success. WARP's second
frame retained all four of frame 1's colors through the sampling
deadline in both runs. Frames 3 and 4 matched both the framebuffer
and desktop on all runs. The sequence always ran the two frames
without readback first, so the result leaves the cause of the WARP
staleness open.

The three runs used a disposable G03 child with private EFI and TPM
copies and the original disk chain opened read-only. Windows validated
the .344 catalog under the existing trust configuration. All nine
installed package files and the loaded kernel module matched the
`d853766e700c4c79c5c16c36b437bae3299e4b82` package manifest.

The first child boot required a directory permission correction. The
candidate cold boot required restarting its private swtpm process against
the same child TPM state. The first native launch exposed a DLL search
flag error in the probe. The measured runs used the corrected executable
and limited interactive tasks that invoked it directly.

G03 returned to the original seven-layer disk chain and driver
`2026.11.18.330` (`oem7.inf`) at Code 0. Before the restore boot, the
original disk, EFI variables and TPM state matched their pre-child
hashes. The original definition, mdev, TPM socket, loaded miniport and
UMD hashes matched after boot. Code Integrity remained at kernel
enforcement 2 and user-mode audit 1. AppIDSvc, AppLocker policy, Secure
Boot and boot settings matched the baseline. The temporary tasks and
child disks were removed.

All six host tests passed. The native logs and rollback evidence are
in `/mnt/data/g03-angle-window/evidence.tar.gz`.
