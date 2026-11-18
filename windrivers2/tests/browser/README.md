# ANGLE draw and present on windrivers-w11-03

The workload draws an indexed, textured quad with WebGL 2 and moves a white marker on every animation frame for 30 seconds. It checks six exact RGBA pixels on the first and last frames and reports context loss, GL errors and frame intervals. Keep the window foregrounded at the same display resolution, scale and refresh rate for each run. The frame intervals measure browser animation callbacks. Use an interactive console recording of the moving marker and four colored quadrants to verify presentation.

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

## Access record from this checkout

At baseline `0f5aacf`, `ssh -o BatchMode=yes -o ConnectTimeout=4 edi 'virsh domuuid windrivers-w11-03'` failed to resolve `edi`. The documented host address `192.168.88.3` accepted an SSH connection, but a batch-mode authentication attempt using the local default account returned `Permission denied (publickey,password)`. The local environment had no libvirt socket, and no direct address for this guest was recorded in the repository. The live guest UUID, slice assignment and disk therefore remain unverified.

The checkout INF declares version `2026.11.18.325` for
`PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE`. The default build advertises a
D3D feature level 10.0 pipeline. The experimental build setting
`OSVGPU_EXPERIMENTAL_D3D10_1=1` changes the advertised pipeline to 10.1.
Record which build was installed. Neither the source INF nor the historical
G04 results identify the driver currently installed on G03.

The local software control passed with Playwright 1.65.1 and Chromium
159.0.8154.6 using `--use-gl=angle --use-angle=swiftshader
--enable-unsafe-swiftshader`. The unmasked renderer and browser GPU report
both identified SwiftShader (Subzero). All 12 readbacks matched across
1,800 frame intervals. This run measures local headless browser animation
and provides no Windows GPU-engine or interactive presentation evidence.
The six native tests passed. The WDDM compile check stopped at its SDK/WDK
path prerequisite.
