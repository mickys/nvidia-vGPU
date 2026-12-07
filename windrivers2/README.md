# windrivers2

Open-source Windows guest driver for the NVIDIA vGPU mdev already running on
the host. The host plugin stays NVIDIA's. This tree contains the WDDM
miniport, Direct3D user-mode driver, and opt-in amd64 OpenGL ICD.

## Qualification status

- G01 WDDM .336 passed 362 visible Direct3D presentation samples on the
  NVIDIA-owned output. HWND and DirectComposition flip still presented gray
  despite correct application back-buffer readbacks.
  [G01 evidence](notes/native-rgb10a2-20261119.md)
- G02 passed direct and indexed textured MRT, including mixed RGB10A2 and
  BGRA8 sRGB targets. G03 independently qualified standalone RGBA16F
  rendering, sampling, and copies. Combined .340 and .343 also passed
  native FP16, and .343 passed event-query shared-texture handoff.
  [Direct3D evidence](PLAN.md#native-fp16-qualification)
- G04 WGL .349 passed standard WGL context setup, exact readbacks and
  300 visible swaps on the .334 WDDM base. The extension is test-signed.
  [WGL evidence](notes/g04-wgl-349-20261119.md)

Ordinary warm restart can return Code 43, and timeout recovery, representative
game workloads, and stock-browser hardware WebGL remain open. The current
acceptance criteria and lane rules are in [PLAN.md](PLAN.md#windows-vgpu-driver-completion-criteria).

The opt-in ICD has a bounded immediate-mode `GL_TEXTURE_2D` path. It accepts
power-of-two images through 1024 per axis, with zero border and unpack
alignment. Uploads use `GL_RGB` or `GL_RGBA` with `GL_UNSIGNED_BYTE` and
RGB or RGBA internal formats. Named images and filter parameters share
through `wglShareLists` within the existing same-format restriction. The
default texture, binding, coordinates, enable state and environment mode
belong to the context.

Sampling uses `glTexCoord2f[v]`, repeat wrapping, nearest or linear filtering
within and between mip levels, and the `GL_MODULATE` and `GL_DECAL` texture
environments. Mipmapped filters require consistent images down to 1×1.
Incomplete textures leave the primary color unchanged. The texture input
is linear RGBA8 after upload conversion. On the sRGB-capable window format,
framebuffer sRGB controls output encoding.

Full image replacement and rectangular updates of allocated levels use the
same upload formats and unpack alignment. Automatic mip generation,
texture matrices, texture coordinate arrays, other texture targets and
environment modes, and image or parameter commands inside display lists
remain unsupported.

## Read-only PnP capture

In elevated Windows PowerShell, pass the complete assigned PCI instance ID.
For example, on G03 from the checkout root:

```powershell
powershell.exe -NoProfile -NonInteractive -File .\windrivers2\tools\capture-wddm-pnp.ps1 -InstanceId 'PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&REV_A1\4&28aa03cd&0&0012' > g03-pnp.log
```

The default window runs from the guest boot through the capture timestamp.
An explicit `-StartUtc '2026-11-18T19:31:02Z'` includes retained history.
Device properties and service state always describe the current capture.
Matching event XML preserves channel, timestamp, record ID, and payload.
`ScannedRecords=0` means the query found no events in that window.
A positive scan count with zero matches means the query returned events
for other instances or events without the supplied instance. Metadata,
query, and XML parse errors are labeled and cause exit 1. An unavailable
`ProblemStatus` stays distinguishable from a raw status of zero.

For a cold adapter-registration failure, add `-IncludeAdapterRegistration`.
It saves exact-instance Kernel-PnP 1011 and unassigned DxgKrnl Admin
457/549 XML from the current boot, regardless of `-StartUtc`.
With independently verified base media, also pass `-Package wddm`,
`-PublishedInf <oemN.inf>`, `-VerifiedPackageDirectory <path>`, and
`-RequireBoundBase` to pin the selected INF, catalog and payload hashes.
See [startup evidence and attribution](notes/wddm-startup-autologger.md#attributing-a-cold-registration-failure)
for the limits of these records.

Run the regression checks on Windows with
`powershell.exe -NoProfile -NonInteractive -File .\windrivers2\tests\test_capture_wddm_pnp.ps1`.

## Native browser ETW collection

Use `rounds run <tree> --tests firefox-qualification` for managed Firefox
launch, ETW capture and module evidence.

To build the standalone native collector on the host, use a fresh run directory
under workspace `tmp/runs/` and keep all temporary files there:

```sh
export TMPDIR=/root/.t3/worktrees/vgpu-drivers/tmp/runs/G03/my-capture-build
export TMP="$TMPDIR" TEMP="$TMPDIR"
mkdir -p "$TMPDIR"
make -C windrivers2 native-etw-collector \
  NATIVE_ETW_RUN_DIR="$TMPDIR" NATIVE_ETW_OUTPUT="$TMPDIR/native-collector.exe"
```

The build requires x86_64 MinGW GCC and Windows import libraries for
Advapi32, Wevtapi, Ole32, and Bcrypt. Run the executable from an elevated
Windows console with Code Integrity Operational enabled:

```text
native-collector.exe --output NEW_DIRECTORY browser-etl-loss.exe [--duration-seconds N]
```

Without a duration, launch and close the browser from the interactive session,
then press Enter in the collector console (30-minute limit). The output
is a new directory containing session and stop identity receipts, ETL loss
counters, UTC/QPC clock evidence, and, only on complete capture, ETL and CI
exports plus final `capture.json`. Exit 0 requires an owned logger stop,
loss-free ETL, and Code Integrity bookmarks spanning the capture. A missing
post bookmark leaves partial evidence (`etl-evidence.json` and `clock.json`)
and exits 1; do not treat that as CI continuity qualification.

## Earlier qualification

Test-signed build .324 reached Code 0 on G04 with the experimental WDDM KMD
and D3D10 UMD. Its hardware tests covered
clear/readback, native vertex and pixel shaders, constant buffers, sampled
RGBA/BGRA textures, typed buffer loads, indexed and instanced draws,
mipmaps, blending, depth and stencil, and render-target-to-shader-resource
transitions. The D3D11 runtime uses feature level 10.0 for shader rendering
and Direct2D. Build .324 passed 60 raster and 36 depth-bias cases plus
automatic mip generation, mip render-target views, same-texture mip
copies, and sampling a disjoint mip while drawing into the same texture.

On the logged-in G04 desktop, .319 also displayed all 120 expected frames
from an indexed, textured, depth-tested D3D10 swap chain in each of two runs,
using the default copy path and opt-in batched backing. DWM and the shell processes stayed up during the run. Direct3D
coverage remains limited to the implemented paths. See the
[validation record](PLAN.md#319-interactive-presentation-regression).

`.264` passed four typed-buffer GPU cases with exact pixel results, including
view subranges, rebinding, and updates. `.266` passed exact clear/readback at
32×32, 800×600, 960×640, 1920×1080, and 2048×2048. The largest case checks all
4,194,304 pixels and uses 16 MiB per surface. Single-level indirect PFN tables
remove the earlier 501-page allocation limit. See the
[buffer report](notes/buffer-srv-20261117.md) and
[large-allocation report](notes/indirect-pfn-265-20261117.md).

`.267` replaces per-page mapping RPCs with one range mapping per resource.
Its build and CPU tests pass; all five hardware surface sizes pass exact
readback with no device-removal error. That full matrix took 98 seconds on G04.
`.268` also accepts DWM's mandatory primary allocation and reaches successful
SetDisplayMode. `.269` implements indexed draws; all six hardware cases match
WARP for 16/32-bit indices, binding offsets, first index and signed base vertex,
including shader-visible vertex IDs. Clear and texture regressions pass. See
[indexed rendering evidence](notes/indexed-draw-269-20261117.md).

`.270` widens texture dimensions for DWM's 2080×800 bitmap, retaining the
16 MiB allocation cap. Its hardware attempt exposed a missing MPO3 cleanup
callback and kernel bugcheck before standalone probes ran. `.271` adds that
bounded cleanup callback. Hardware clears/readback pass at 2080×800, 8192×1
and 1×8192; wide BGRA sampling and indexed regressions also pass. DWM remains
alive across the five-minute fault-capture window, but Explorer and Start Menu
still fail, and interactive presentation remains unverified.
See [wide-texture and cleanup evidence](notes/wide-textures-270-20261117.md)
and PLAN.md for the current installation and running-process state.

Visible presentation first passed on `.281`. `.282` then passed 240 consecutive
exact red/green screen-pixel checks on OSVGPU DISPLAY2. DWM, Explorer, Search
and Start Menu remained alive with zero recorded shell crashes since boot.
The single-instance indexed callback fix, R8_UINT support and compiler fixes
are documented in the [milestone report](notes/driver-milestone-282-20261117.md).

General Direct3D compatibility, timeout recovery, and performance qualification
remain open. The failures below are historical evidence.

The shader compiler tools now run natively on Windows G04. The colour VS/PS
fixtures produce SM89 code and shader headers identical to the Linux compiler
build. This validates CPU compilation only; the in-process SM4/signature ABI also passes on G04. The UMD compiler hookup
is installed with `.246`. Source `.246` now constructs allocation-index Draw
packets and encodes native vertex, viewport, target, VS/PS and primitive state.
CPU tests exercise the actual UMD packet through KMD validation and encoding.
The signed package includes the compiler DLL dependencies. On G04, a clean
process compiled VS/PS shaders through the installed package and drew a red
full-screen triangle over a blue clear: all 2048 staging pixels matched red,
with no device removal. The 32-frame/64-clear regression also passes on `.246`.
These results validate the admitted resource-free, opaque, depth-disabled path.
`.249` also passes the 16-case GPU raster matrix for culling, winding, default
raster state, solid and wireframe fill. `.250` passes six GPU constant-buffer
cases: VS/PS reads, updates, rebinding, and zero-backed unbound slots, alongside
the clear and raster regressions. See [the CB report](notes/constant-buffer-gpu-250-20261117.md).
General pipeline/resource support and recovery remain unfinished; visible
presentation was subsequently demonstrated on .281. See [the validation report](notes/shader-draw-246-20261117.md).

The queued scheduler originally used a host semaphore that disabled
wait-for-idle. Its semaphore/GPGET counters establish FIFO progress, rather than
guaranteed engine completion. `.240` fixes that ordering. Its runtime readback
confirms a red RGBA source
and correctly converted red BGRA shared destination, and its 64-clear regression
passes. Visible screen pixels still fail while DWM repeatedly crashes. A separate
preemption callback replaces a confirmed crashing stub; `.240` observed one
request and one successful report with no pending preemption.

See [PLAN.md](PLAN.md) for current live state, authorized target-only validation,
and evidence. Builds, copied vendor code, dumps and binaries stay local.

Run one page transfer, or exercise ring wrap with repeated pages:

```text
osvgpu-copy-escape.exe
osvgpu-copy-escape.exe --repeat 515
```

```sh
make test
```

`make test` prints `ok` when the header, the known ring descriptor
`0x00000007:0x801c200b`, and the setup/kick program match the 535 layout.
Run `make test-umd` with the same SDK/WDK paths as the UMD build to exercise
Windows callbacks under Wine. Set `WINDOWS_TEST_RUNNER` if your Wine loader
uses a different command.

For offline WoW64 D3D9/D3D10 DDI work, build the standalone PE32 UMD
with i686 MinGW-w64 GCC and windres, the Windows SDK/WDK UMD headers,
and `llvm-readobj` for PE export verification:

```sh
make wddm-umd-wow64 BUILD="$run/build" \
  SDK_SHARED="$sdk/shared" SDK_UM="$sdk/um" \
  WDK_SHARED="$wdk/shared" WDK_UM="$wdk/um"
```

The DLL is written to `$run/build/wow64/osvgpu-wddm-umd.dll`. It keeps
the x86 `APIENTRY` calling convention and exports the exact names
`OpenAdapter`, `OpenAdapter10`, and `OpenAdapter10_2`. The WDDM runtime
callbacks use native x86 WDK declarations. Adapter info, allocation
metadata, and command packets shared with the amd64 KMD retain fixed
widths. The UMD zero-extends user backing pointers into 64-bit wire fields.

Windows discovers a 32-bit UMD through `UserModeDriverNameWoW`. A future
Driver Store package needs a separate x86 DLL path alongside the amd64
one. This target is for direct fixture loading. The amd64 INF and package
remain the install path. [WDDM 2.1 Driver Store rules](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/wddm-2-1-features)

The shader compiler path requires an x86 `osvgpu-shader-compiler.dll`
and its x86 dependencies next to the WoW64 UMD. The pinned compiler
bundle supplies amd64 DLLs. Adapter, clear, and copy fixtures can use
mocked runtime callbacks independently of the shader compiler and GPU.

Set `OSVGPU_GEN` to an absolute path to the `osvgpu-gen` link to the
rounds executable, or install that link on PATH. The managed build supplies
its own link.

To build the WDDM miniport with Clang/LLD and an extracted Microsoft SDK/WDK:

```sh
make wddm \
  SDK_SHARED=/path/to/sdk/Include/10.0.x/shared \
  WDK_SHARED=/path/to/wdk/Include/10.0.x/shared \
  WDK_KM=/path/to/wdk/Include/10.0.x/km \
  WDK_KM_LIB=/path/to/wdk/Lib/10.0.x/km/x64 \
  LLD_LINK=/path/to/lld-link
```

The WDK library directory must include `displib.lib`, `ntoskrnl.lib`,
`hal.lib`, and `BufferOverflowK.lib`. The separately built legacy probe KMD
(`make win`) is experimental and is not linked into the WDDM image.

Set `OSVGPU_KMD_SYMBOLS=1` when building `wddm` or `wddm-package` to
produce a matching `osvgpu-wddm.pdb` in `BUILD`. Keep it with the exact
signed SYS used for crash analysis or Microsoft signing review. Compare
the CodeView GUID and age from `llvm-readobj --coff-debug-directory`
with `llvm-pdbutil dump -summary` before pairing them.

For a signed release archive, run `make wddm-release` with the same SDK,
WDK, compiler payload, catalog generator, and signing inputs as
`wddm-package`. Use absolute paths in `OSVGPU_COMPILER_STAGE_ARGS` and
for external tool or flag overrides that refer to files. The release target
requires a clean tracked Git checkout. It exports the pinned `windrivers2`
tree into private scratch and builds there with an empty build directory.
Pass the path to an existing signing key via `OSVGPU_KEY`, or use the
key in the caller's `BUILD` directory. Omitted certificate and CA key paths
use the isolated build's defaults. Set the PEM and DER paths explicitly
to reuse an established publisher and CA.

The archive contains `wddm/`, `SOURCE-REVISION`, `DRIVER-VER`, `BUILD-FLAGS`, and a detached
CMS signature over `SHA256SUMS`. The manifest covers the final packaged
bytes, including the catalog, signed binaries, compiler inputs manifest and
any PDB. The source revision identifies the tracked project files.
`BUILD-FLAGS` records the normalized named SYS and UMD switches from the
clean-export build, including public graphics gates, the UMD interface
revision, internal features, UMD tracing, and SYS symbols. Release switches
use 0 or 1; the UMD interface version is recorded in hexadecimal. Use named
switches for release builds. Raw SYS compiler and debug flag overrides are
outside this provenance contract. The SDK/WDK, compiler and catalog generator,
external compiler inputs and signing tools are separate inputs. Hashes in the
compiler inputs manifest describe its own staging inputs before signing.

Set `OSVGPU_RELEASE_DIR` to a new directory on a Linux filesystem supporting
`renameat2` with `RENAME_NOREPLACE`. Publication moves the complete verified
archive into place atomically and fails if the destination already exists.
If termination interrupts the build before publication, retry at the same
destination. After the terminated build and its children have exited, remove
its leftover private `.wddm-release-*` scratch directory from the destination's
parent. It can contain the generated test CA key.

From the archive root, verify with the publisher certificate and CA
obtained from the release trust record, then check the package hashes.

```sh
openssl cms -verify -binary -inform DER -in SHA256SUMS.p7s \
  -content SHA256SUMS -nointern -certfile /trusted/publisher.pem \
  -CAfile /trusted/root.pem -purpose any -out /dev/null
sha256sum --strict --check SHA256SUMS
sha256sum SHA256SUMS
cat DRIVER-VER SOURCE-REVISION
```

Record the manifest SHA-256 with results. To identify a copy of a package,
match its INF, SYS, UMD and catalog SHA-256 values against the authenticated
manifest before reading the source revision. Multiple builds can share
one `DriverVer`.

Install and roll back the base miniport and UMD as one matched package. Verify
the loaded SYS and UMD paths and hashes against that package after activation
and any required restart. The allocation-private ABI retains version 1 for
legacy descriptors with a zero reserved word, including ordinary shared UNORM.
Shared sRGB or typeless allocations that carry a separate view format use
version 2. Recreate shared resources after changing packages. Legacy
descriptors reopen using their stored format because they have no separate
view format. Standard primary and standard shared surfaces keep their own
version-1 descriptor.

`.273` validates ordered region and full-resource copies on hardware: all
1024 sampled pixels match after GPU and staging source overwrites. Nine
texture and six indexed regression cases also pass. Nonblocking Map now
translates runtime lock contention into the required D3D10 DDI busy result.
On .273 DWM failed during gradient generation after rejecting a 1024×1 BGRA
resource at the mip/array/sample check; visible presentation is unverified.
See [copy and Map evidence](notes/map-busy-273-20261117.md).

`.275` adds hardware-validated tiled mipmaps: all eight mip cases pass,
including the DWM1024×1/11-level texture, LOD clamps, fractional mip blending,
narrowed views, partial updates, and staging readback. Nine texture and six
indexed regressions pass. On .275 DWM failed later during deferred drawing with
`MILERR_NO_HARDWARE_DEVICE`; stable presentation was unverified on that build. See
[mip validation evidence](notes/gradient-resource-investigation-274-20261117.md).

Build .276 adds single-render-target blending: separate color/alpha operations,
blend constants, and channel write masks. Its 12-case hardware probe passed
12288 pixel checks against a WARP-checked arithmetic reference (one-LSB
UNORM tolerance); 8 mip, 9 texture, and 6 indexed regression cases passed. Immediate
constant-buffer bindings keep the largest indexed textured blended command
at 755 dwords within the existing 768-dword limit. Dual-source blending and
alpha-to-coverage remain unsupported.

The .276 interactive swap chain returned success but displayed black instead
of red, and DWM faulted.
The next diagnostic build .277 records rejected vertex formats and fetch
ranges; validation has not been relaxed to bypass those failures.

Build .300 starts on G04 after a fresh mdev worker. Its interactive
D3D10 probe displayed 120 alternating frames using indexed draws, texture
sampling, and depth testing with opt-in batched GPU backing
(`OSVGPU_GPU_COLOR_COPY=2`). Four concurrent offscreen depth and stencil
probes also passed 376 exact pixel checks. The async queue reached three
entries and drained with zero completion timeouts. A live update from
.299 timed out on adapter start and required the G04 mdev reset.
See [the .300 checkpoint](PLAN.md#300-graphics-fence-notification-ordering).
