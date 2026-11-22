# ANGLE draw and present on windrivers-w11-03

The workload draws an indexed, textured quad with WebGL 2 and moves a white marker on every animation frame for 30 seconds. It checks six exact RGBA pixels on the first and last frames and reports context loss, GL errors and frame intervals. Keep the window foregrounded at the same display resolution, scale and refresh rate for each run. The frame intervals measure browser animation callbacks. Use an interactive console recording of the moving marker and four colored quadrants to verify presentation.

The last `presentationSamples` values identify the expected RGB and
viewport-relative CSS coordinates for the final frame. Keep the page at
the same scroll position and zoom when saving a viewport screenshot.
For a window or desktop capture, also account for the viewport's origin
inside the capture. The pixel ratio is included for captures at device
resolution.

Firefox can report the graphics and WebGL adapters in `about:support`.
Capture that report and the probe JSON from the same profile. A null
renderer or the masked `WebKit WebGL` string does not identify the
adapter. Use the browser graphics report and process engine evidence
to establish hardware acceleration.

Open `angle.html?webgl=1` for an explicit WebGL 1 run with the same indexed
geometry, texture and pixel checks. Use it to distinguish a WebGL 2 feature
gate from a failure in the rendering path. The default URL requests
WebGL 2, and each report records the requested and actual WebGL versions.

## Confirm the target and record the baseline

Run from the Linux checkout. Confirm that the active and persistent disk paths are the expected assigned Windows image and that the active display device references the expected slice. Retain these records with the baseline evidence.

```sh
vm=windrivers-w11-03
slice=6f73ca47-45cd-4d06-ba4c-318e9c42bacc
ssh edi virsh domuuid "$vm"
ssh edi virsh domstate "$vm"
ssh edi virsh domblklist "$vm" --details
ssh edi virsh domblklist "$vm" --inactive --details
ssh edi virsh dumpxml "$vm"
ssh edi mdevctl list | grep -F "$slice"
ssh edi virsh qemu-agent-command "$vm" "'{\"execute\":\"guest-get-host-name\"}'"
python3 windrivers2/tools/w11_guest.py device-id "$vm"
```

Record the host-side backing chain and verify a restorable disk checkpoint or a pre-change recovery image for this VM before installing. Export the current OEM INF package and record its ID, service name, signer and binary hashes before replacing it. Keep installer input, signing output and logs in paths dedicated to this checkout and guest. The WDDM build inputs and entry points are in the [driver README](../../README.md) and [Makefile](../../Makefile).

Run in the guest's interactive Windows session. Repeat after installing the candidate and again after reboot. Use a different evidence directory for each round.

```powershell
$out = Join-Path $env:LOCALAPPDATA 'osvgpu-angle-baseline'
New-Item -ItemType Directory -Force $out | Out-Null
hostname | Out-File "$out\hostname.txt"
pnputil /enum-devices /class Display /drivers | Out-File "$out\display-devices.txt"
pnputil /enum-drivers /class Display /files | Out-File "$out\display-packages.txt"
Get-CimInstance Win32_PnPEntity -Filter "PNPClass='Display'" |
  Select-Object Name, PNPDeviceID, Service, ConfigManagerErrorCode |
  Format-List | Out-File "$out\display-status.txt"
Get-CimInstance Win32_OperatingSystem |
  Select-Object Caption, Version, BuildNumber, LastBootUpTime |
  Format-List | Out-File "$out\windows.txt"
Start-Process dxdiag.exe -ArgumentList "/whql:off /t `"$out\dxdiag.txt`"" -Wait
```

Run the existing `osvgpu-wddm-status.exe`, `osvgpu-d3d11-device-test.exe`, `osvgpu-d3d10-draw-test.exe` and `osvgpu-d3d10-present-test.exe` from the matching driver build. Save output and exit codes. Capture a console recording of moving and resizing a window and record DWM's PID and GPU-engine counters. Record any device restart, DWM crash, black frame or display reset, including after a reboot.

## Launch Edge

Copy `angle.html` into the assigned guest's evidence directory. Use a distinct profile per round and mode, and close the workload's browser window between runs. Record the exact browser version and command line from `edge://version`.

```powershell
$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
(Get-Item $edge).VersionInfo | Format-List FileVersion, ProductVersion
Get-FileHash $edge, "$out\angle.html"
$url = ([uri](Join-Path $out 'angle.html')).AbsoluteUri
# Run these modes separately with the same workload.
Start-Process $edge "--user-data-dir=`"$out\edge-default`" --no-first-run $url"
Start-Process $edge "--user-data-dir=`"$out\edge-d3d11`" --no-first-run --use-angle=d3d11 $url"
Start-Process $edge "--user-data-dir=`"$out\edge-warp`" --no-first-run --use-angle=d3d11-warp $url"
Start-Process $edge "--user-data-dir=`"$out\edge-swiftshader`" --no-first-run --use-angle=swiftshader --enable-unsafe-swiftshader $url"
```

For each launch, save the page's JSON and a console recording. Save the `edge://gpu` report from the same profile, including the active adapter, ANGLE renderer, feature status, driver workarounds and GPU-process log. If default and explicit D3D11 differ, try one further distinct profile with both `--use-angle=d3d11` and `--ignore-gpu-blocklist` and compare the GPU reports. Verify what each mode actually selects, since a requested backend can fail or fall back.

Start counter collection in a second PowerShell window shortly before launching the workload and replace `MODE` with the run label. Capture the process list while the workload is active.

```powershell
$mode = 'MODE'
$counters = Start-Job -ArgumentList $out, $mode -ScriptBlock {
  param($directory, $label)
  Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples 45 |
    ForEach-Object { $_.CounterSamples } |
    Select-Object Timestamp, InstanceName, CookedValue |
    Export-Csv "$directory\$label-engines.csv" -NoTypeInformation
}

# Run this during the active workload.
Get-CimInstance Win32_Process -Filter "Name='msedge.exe' OR Name='dwm.exe'" |
  Select-Object ProcessId, ParentProcessId, SessionId, CommandLine |
  Export-Csv "$out\$mode-processes.csv" -NoTypeInformation
Receive-Job $counters -Wait
```

Correlate the Edge `--type=gpu-process` PID, adapter LUID and active 3D engine with the active adapter and renderer from the GPU report. If adapter attribution or PID sampling is missing, use a GPU activity ETW trace (DxgKrnl and process events) to map engine activity to the adapter and process before claiming hardware acceleration. Compare against both software modes, since DWM can use a hardware composition engine even when WebGL uses software. Classify rendering correctness from the readbacks and presentation from the console recording. Compare repeated runs of the same mode and keep the software-control results alongside them.

## Launch stock Firefox

On an authorized G01 run, use Windows PowerShell 5.1 in the interactive
console. Copy `run-firefox-qualification.ps1` and `angle.html` to the same
directory and use the read-only desktop collector built by
`make desktop-adapter-identity`. Start each WebGL version in a new output
directory. This entry point uses the normal Firefox sandbox and the existing
Windows and browser policies.

```powershell
$fox = 'C:\Program Files\Mozilla Firefox\firefox.exe'
$collector = 'C:\qualification\osvgpu-desktop-adapter-identity.exe'
$out = 'C:\qualification\firefox-webgl2'
.\run-firefox-qualification.ps1 -Firefox $fox -DesktopCollector $collector -OutputDirectory $out -WebGL 2
```

Dismiss first-run prompts through the browser UI and leave the workload in
the foreground on the OSVGPU primary display. The runner invokes **Start
measured frames** once the first process snapshot and counter baseline are
saved. Keep Firefox open and retain the full JSON from the workload and
the Firefox `about:support` report from that profile after the run. Compare
Firefox's active adapter with the joined PnP and DXGI identity. Check the
renderer and both sets of six exact pixel readbacks, and use the captured
canvas and console recording to verify visible delivery.

For an opt-in exit observation, add `-ObserveExitSeconds 120` (maximum
600). When the runner prompts after capturing the workload, save the page
JSON and `about:support`, then close Firefox normally within that window.
The runner never closes or relaunches the browser. Startup or interrupted
workload failures take an immediate snapshot instead. The default still
returns without waiting and leaves Firefox open.

`browser-exits.json` keeps separate process-object observations for the
actual launcher and the profile-matched HWND root. It records each retained
handle's PID and available creation UTC and session, the selected HWND,
whether the two identities match, the runner phase, and the actual
unsigned OS exit code if readable. A timeout or unavailable handle leaves
the code unknown. Launcher and root exits are independent evidence when their identities
differ. Parentage comes from the separate process trace. A nonzero browser exit is separate from the
workload verdict. The runner does not observe child exits. For child
lifetimes and stronger image/exit attribution, retain the separate
[pre-launch ETW capture](prelaunch-trace.md) through the operator's normal
close. Join the runner's OS process times to the trace independently of the
provider's CreateTime tokens and stop events.

The new output directory contains both desktop logs and exit codes, both
process inventories with creation times, the GPU Engine CSV, the page
result extracted from the title, desktop screenshots and the arguments
for the GPU-child join. Copy the evidence directory to the offline parser
machine. Preserve the Windows executable and profile strings in
`join.json` verbatim. With Python 3 installed, the following PowerShell
example runs the offline join from `windrivers2`:

```powershell
$j = Get-Content "$out\join.json" -Raw | ConvertFrom-Json
python tools/check_firefox_gpu_activity.py `
    --desktop-before "$out\desktop-before.log" --desktop-after "$out\desktop-after.log" `
    --process-before "$out\process-before.csv" --process-after "$out\process-after.csv" `
    --engines "$out\engines.csv" --capture-run "$out\capture-run.json" `
    --start $j.startUtc --end $j.endUtc `
    --root $j.root --worker $j.worker --role $j.role --executable $j.executable --profile $j.profile
```

A blocked WebGL context retains its failure in `workload.json`. A passed
page and a successful capture still require the strict join and the renderer,
readback and visible-canvas checks before claiming hardware WebGL.

For a strict offline module join, retain the complete `capture-browser-etw.ps1`
directory (`kernel.etl`, `ci.evtx`, both XML exports, `capture.json`,
`launch.json`, and `launch-receipt.json`). Generate `modules.json` with
`ingest-browser-etw.py` from that directory. Supply `--trace-capture` with
that directory, `--module-bundle` with `modules.json`, `--module-receipt`
with the runner's `module-receipt.json`, `--expected-luid` with the hardware
LUID, and `--package-pin` with a separate trusted JSON artifact:

```json
{"source":"trusted-package-pin-v1","modules":{"osvgpu-wddm-umd.dll":{"path":"\\\\Device\\\\HarddiskVolume3\\\\Driver\\\\osvgpu-wddm-umd.dll","sha256":"<64 lowercase hex digits>"},"osvgpu-shader-compiler.dll":{"path":"\\\\Device\\\\HarddiskVolume3\\\\Driver\\\\osvgpu-shader-compiler.dll","sha256":"<64 lowercase hex digits>"}}}
```

Authenticate and retain that pin through the signing or package-delivery
channel before capture. The checker compares it with regenerated trace records
and the independent live-process receipt. A capture-directory edit cannot
change the expected module identity. A successful offline join establishes
consistency of these trusted inputs; it does not prove native execution or
loaded-memory bytes. Keep the native process, image and policy evidence for
those claims.

## Rebuild the Windows shader compiler

The standalone build uses Mesa 26.3.0
(`0a6fa60abb737d26ac8a316a4aad7c9ddf64f9e4`) and vkd3d headers at
`cf315f982ada1f3eca5feb05246c20e9f0751bdc`. Supply Git checkouts of those
revisions and the matching amd64 `libvkd3d-shader-1.dll`. The configuration
copies Mesa into the build directory and links the NAK backend with this
checkout's `src/compiler/compiler.c` and `src/shader.c`.

The vkd3d frontend can be built from the same pinned checkout. Install
Autoconf, Automake, Libtool, pkg-config, Bison, Flex, Perl JSON, MinGW-w64
WIDL, and Vulkan and SPIR-V headers. Point `$cross_headers` at a directory
containing only the Vulkan and SPIR-V include trees.

```sh
(cd "$vkd3d_repo" && autoreconf -fiv)
mkdir -p "$vkd3d_build"
(
  cd "$vkd3d_build"
  CC=x86_64-w64-mingw32-gcc-posix WIDL=x86_64-w64-mingw32-widl \
    CPPFLAGS="-I$cross_headers" SONAME_LIBVULKAN=vulkan-1.dll \
    "$vkd3d_repo/configure" --host=x86_64-w64-mingw32 --disable-demos --disable-tests
  printf '%s\n' 'shader-prerequisites: $(BUILT_SOURCES)' | make -f Makefile -f - shader-prerequisites
  make -j8 libvkd3d-shader.la
)
vkd3d_dll="$vkd3d_build/.libs/libvkd3d-shader-1.dll"
vkd3d_gcc_runtime=$(x86_64-w64-mingw32-gcc-posix -print-file-name=libgcc_s_seh-1.dll)
```

Put Meson, Ninja, MinGW-w64 POSIX GCC, bindgen, cbindgen, and the Rust tools
on `PATH`. Use Rust with the `x86_64-pc-windows-gnu` target installed and
make libclang available to bindgen. Run from the repository root.

```sh
python3 windrivers2/tools/configure_windows_compiler.py --rustc "$rustc" \
  --standalone "$build_root" "$mesa_repo" "$vkd3d_repo" "$vkd3d_dll"
ninja -C "$build_root/mesa-nak-windows" src/nouveau/compiler/osvgpu-shader-compiler.dll
```

When running the WDK `wddm-package` build, set
`OSVGPU_COMPILER_STAGE_ARGS` to pass the standalone outputs directly. Supply
the GCC runtime that matches the vkd3d DLL.

```sh
make -C windrivers2 wddm-package \
  OSVGPU_COMPILER_STAGE_ARGS="--standalone \"$build_root\" \"$vkd3d_repo\" \"$vkd3d_dll\" \"$vkd3d_gcc_runtime\"" \
  SDK_SHARED="$sdk_shared" SDK_UM="$sdk_um" WDK_SHARED="$wdk_shared" \
  WDK_KM="$wdk_km" WDK_UM="$wdk_um" WDK_KM_LIB="$wdk_km_lib" \
  OSVGPU_ENABLE_D3D10_CLEAR=1 OSVGPU_EXPERIMENTAL_D3D10_1=1
```

Keep the compiler ABI probe results for `vs_4_0`, `vs_4_1` and the
`textured-draw.ps.dxbc` fixture with the package hashes and toolchain versions.
Build the UMD with `OSVGPU_ENABLE_D3D10_CLEAR=1` and
`OSVGPU_EXPERIMENTAL_D3D10_1=1` to match the G03 baseline.

## Signed baseline observations on G03

The signed `0f5aacf` baseline package `.325` was built with
`OSVGPU_ENABLE_D3D10_CLEAR=1 OSVGPU_EXPERIMENTAL_D3D10_1=1`. The guest's
installed package was `oem4.inf`. DXGI exposed the vGPU as adapter index 0,
PCI `10de:26b1`, LUID `00000000:00006c98` for this boot. Confirm the LUID
again after reboot.

Build and run the native capability probes on the same guest as Edge:

```sh
make -C windrivers2 BUILD=/tmp/osvgpu-angle-probes \
  /tmp/osvgpu-angle-probes/osvgpu-d3d10-clear-test.exe \
  /tmp/osvgpu-angle-probes/osvgpu-d3d11-device-test.exe
```

Run `osvgpu-d3d10-clear-test.exe` with no arguments and
`osvgpu-d3d11-device-test.exe` both with no arguments and with
`--feature-10-1`. On G03, legacy `D3D10CreateDevice` reported
`E_FAIL (0x80004005)` for BGRA8 and the clear probe passed 2,048 pixels in
RGBA8. With `D3D10CreateDevice1` at feature levels 10.0 and 10.1, and with
`D3D11CreateDevice` at feature level 10.1 with and without the BGRA device
flag, the BGRA8 query returned `S_OK` and `0x011ef3f3`.

The Windows Chrome for Testing 142.0.7444.175 ANGLE library selected the
NVIDIA D3D11 adapter and exposed ES 3.0 using `vs_4_1` and `ps_4_1`.
In an EGL pbuffer probe, a red clear read back as `255,0,0,255` with no GL
error. Linking the workload's textured program failed on this adapter.
The same probe selected Microsoft WARP in the software run, linked,
and returned all four expected quadrant colors. These are offscreen
ANGLE results.

For a direct D3D11 reproduction, create a device on the NVIDIA adapter at
feature level 10.1 with flags zero. Use `D3DCompile` on
`float4 main(float4 p:POSITION):SV_Position{return p;}` with entry point
`main`, first as `vs_4_0` and then as `vs_4_1`. Call
`ID3D11Device::CreateVertexShader` with each blob on a fresh device. Both
compiles returned `S_OK`. Creation returned `S_OK` for `vs_4_0` and
`0x8007000e` for `vs_4_1`. The UMD and shader compiler DLL both link
the validator in `src/shader.c` and both must be rebuilt for the SM4.1
framing change. Keep the token version intact through the compiler.

Build the direct probe from the repository root and run it on G03 before
and after installing the candidate. It reports the adapter LUID and the
HRESULT of each step, and exits nonzero if either shader fails.

```sh
x86_64-w64-mingw32-g++ -std=c++17 -Wall -Wextra -Werror -static \
  windrivers2/tests/browser/sm41.cpp -o /tmp/osvgpu-sm41.exe \
  -ld3d11 -ldxgi -ld3dcompiler_47
```

The installed compiler DLL independently accepted the `vs_4_0` DXBC
fixture and returned `OSVGPU_COMPILE_INVALID` for `vs_4_1`. The updated
framing validator accepts both original Microsoft-generated token streams.
The installed vkd3d frontend also translated both DXBC fixtures to
480-byte SPIR-V outputs when called directly.

Chrome's DevTools `SystemInfo.getInfo` identified SwiftShader (Subzero)
in the software profile. A headless SwiftShader control invoked the first
and last frame callbacks directly and matched all 12 RGBA readbacks.
Those callbacks used synthetic timestamps. Explicit D3D11 logged `WebGL2 blocklisted` in an
interactive run. Headless D3D11 failed to create the WebGL 2 context both
with and without `--ignore-gpu-blocklist`, with a GPU-process exit in each
run. These browser results leave GPU initialization and visible hardware
presentation to be verified with the rebuilt signed package.

### G01 stock Brave and Firefox results

On November 19, 2026, Brave 1.100.58 passed all 12 readbacks in each of
four runs (default and WARP, WebGL 1 and 2). ANGLE and GPU-process engine
samples identified Microsoft Basic Render Driver. The browser window on
the OSVGPU-owned DISPLAY2 showed all four expected color quadrants and a
moving marker. The taskbar clipped part of the marker. Firefox 160.0.1
passed WebGL 1 readbacks on Microsoft Basic Render Driver, with its
first-run dialog obscuring the visible workload. Firefox's WebGL 2 gate
stopped context creation before adapter selection.

With explicit NVIDIA adapter selection, Brave reported PCI `10de:26b1`,
LUID `00000000:00006d81`, and an active GPU sandbox. Both modes logged
fatal Skia output-surface errors and three GPU-process crashes. WebGL 1
also logged a D3D11 Texture2D failure with HRESULT `0x8007000e`. The log
does not provide the texture descriptor. Neither run delivered hardware
WebGL pixel readback. Windows PnP continued to report the signed .326
miniport at Code 0. The adapter version in Brave's renderer report was .325.

The private archive at
`/tmp/g01-stock-edbee0a/g01-stock-browser-evidence.zip` has SHA-256
`62ac8260d0087d35f2bcf6ad558bb0e5bbfc21dedd6d1afc34cc1601c5616424`.
See `software-pixel-checks.txt`, the `current/brave-luid-gl*-browser.log`
and matching GPU JSON files, and `guest-health.txt`. Browser sandbox and
Windows policy settings were retained.

### G03 Brave retest on the sRGB-capable driver

Brave 1.100.58 on G03's signed .330 driver passed all 12 WebGL readbacks
in both WARP modes. On NVIDIA-owned DISPLAY2, the window showed the
expected four quadrants and black background. WebGL 2 also showed the
moving marker. The taskbar clipped part of it in this run, which used
the fixture before the marker move in `e68f7cf`.

With NVIDIA selected, Brave initially reported sandboxed ANGLE D3D11
on PCI `10de:26b1`, LUID `00000000:00007284`. Both WebGL modes then
failed before context creation, with no hardware readbacks. Each run
logged three fatal Skia output-surface errors reporting
`backend_format.isValid()=0`. Windows Code Integrity also logged event
3033 for OSVGPU DLLs below the required signing level. The logs do not
establish which format Skia needed or whether the signing rejection
caused the Skia error. The admitted 8-bit sRGB and typeless textures
are verified separately with the native probes.

The guest stayed at Code 0 with its original application-control settings
and the browser GPU sandbox enabled. The temporary task, profiles and
browser files were removed. The evidence archive at
`/tmp/g03-stock-t350fe/g03-stock-brave-evidence.zip` has SHA-256
`65d6f53a90b146d61031cd0343521f93a2db5fc0f8def8fd592ec6658ec54bae`.

### Verify the Firefox desktop captures

Install Python 3 and Pillow on the offline parser machine. Run
`python tests/browser/check_visible_canvas.py <copied-evidence-directory>`
from `windrivers2` and retain its JSON and exit status as the visible-canvas
result. The runner uses a new launch ID and a marker in a reserved row
for each checkpoint. Ordinary animation uses a third row. The marker
positions depend on the launch ID, and the verifier requires the rest of
the strip to be black, including the superseded marker's row.

Each PNG has a digest-linked sidecar with the page's CSS coordinates,
publication and expiry times, and observations bracketing the PNG capture.
The verifier joins the two observations to the launch, HWND owner PID and
owner creation time in capture-run.json. It checks the capture order and
requires both foreground and title observations to match. These point
observations do not measure continuous foreground or process state.

The runner obtains the named canvas's desktop bounding rectangle from
Windows UI Automation before and after capture on the verified primary
display. That rectangle independently anchors the projected quad, marker,
and six tested positions. Keep the window, display, scroll position, and
zoom fixed during measurement. A missed checkpoint, unavailable canvas
bounds, or incompatible DPI fails visible verification. Native mixed-DPI
and multi-display capture are outside this verification scope.

`workload.json` describes WebGL readback. The GPU join and browser graphics
report provide adapter attribution. `browser-process.json` contains the
immediate HWND-root process snapshot taken before any optional exit wait. A visible pass makes no
claim about adapter selection or sustained presentation between checkpoints.
Use `--legacy PNG PNG [PNG ...]` for older screenshots. This reports an
observed quad and moving marker top row, which can include a clipped marker,
without granting a runner-qualified visible pass.

The two checkpoint markers have 78,400 nominal position pairs. Different launches can produce the same pair, and the one-physical-pixel raster tolerance can make neighboring positions pass with the same screenshots. Use the recorded launch ID, process lifetime, and capture timestamps to correlate a screenshot with its run.

### Firefox retained launch boundary

Save a launch journal independently of `capture-browser-etw.ps1` output. The
journal can now be produced during normal native collection: pass the same
new trace directory to `capture-browser-etw.ps1 -LaunchReceiptDirectory` and
`run-firefox-qualification.ps1 -LaunchReceiptDirectory`. The interactive
runner writes `launch-receipt.json` from its pre-workload Win32_Process
snapshot, including FILETIME process births. The trace collector copies that
receipt and records Code Integrity event bookmarks before and after the
launch. It writes `launch.json` only when a later CI event exists; otherwise
retain the capture as incomplete. Keep both files with the four raw and
exported capture artifacts. The checker verifies the receipt digest and
contents against the journal.

For optional independent TDH evidence, also pass `-NativePayload` to the
collector. The Firefox module join verifies its manifest-bound JSONL against
the exported XML one event at a time; retain the JSONL with the raw ETL.

For manual journals, the
journal JSON needs `computer`, `boot`, `start`, `end`, `logger`, `session`,
`root` and `worker` objects (`pid`, `create_time`, full NT `image`), plus
`ci_before` and `ci_after` objects (`record`, `utc`). Record the process
creation keys from an independent process-start observation and the CI record
IDs on both sides of the interval (the capture exports a 30-second CI margin). Preserve the original journal beside
`kernel.etl`, `kernel.xml.txt`, `ci.xml.txt`, and `capture.json`. Run:

```text
python tools/check_firefox_launch_boundary.py --capture capture.json --journal launch.json --kernel kernel.xml.txt --ci ci.xml.txt
```

Keep `kernel.etl` and `ci.evtx` beside `capture.json`. Both evidence tools verify
the raw capture files and the XML exports against the capture manifest.


`evidence=launch_boundary` means only that this recorded scope and the
serialized exports agree. It does not establish module admission, adapter
selection, signed image identity, or WebGL success. Missing birth or CI
brackets leave the result incomplete. Keep the raw ETL and EVTX for independent
review; XML alone cannot authenticate its own origin.

For a strict offline Firefox engine and module join, first produce the
normalized module bundle with `ingest-browser-etw.py` from the verified raw
capture, then pass it to `check_firefox_gpu_activity.py` with
`--module-bundle bundle.json --module-receipt module-receipt.json --expected-luid HIGH:LOW` alongside its usual
desktop, process, engine, and capture arguments. This mode requires positive
engine activity only on the selected NVIDIA adapter, a matching traced GPU
worker birth, and a live API module observation for the expected UMD and shader compiler
in that worker before the workload. The normal runner saves `module-receipt.json`
from `GetProcessTimes`, `QueryFullProcessImageName`, `EnumProcessModulesEx`,
`GetModuleInformation`, and `GetModuleFileNameEx`, plus separate Authenticode
status and installed-file SHA-256. The capture-run digest binds that receipt
to the runner output. The offline join checks the process birth, exact NT
module path and base against ETW, and installed-file hashes against the
expected inventory. A file hash does not measure mapped memory bytes.
The expected inventory and receipt need independent review against trusted
installation media; editing both files can fabricate a portable replay.
Rejections are evidence failures; a portable replay does not qualify a
native browser run.
