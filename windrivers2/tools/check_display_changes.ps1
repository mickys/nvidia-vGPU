# SPDX-License-Identifier: MIT
# Changes the display configuration while the desktop is composed and checks the
# vGPU's output after each change. Each step applies one of Windows' topologies
# (the Win+P choices) with SetDisplayConfig: a real mode set on the adapters.
# After it, the script lists every attached display with its adapter and offered
# modes, and runs check_desktop_updates.ps1 on the vGPU's display, if attached.
# Run as the logged-on user. The last step should be "extend".
#
# Then, on every attached display, it asks for resolutions the display does not
# list (CDS_TEST, then for real); a change that succeeds is checked and undone.
#
#   check_display_changes.ps1 -OutDir W:\run\changes [-Steps clone,extend,external,extend]
#       [-Resolutions 1024x768,640x480,1280x800]
param(
    [Parameter(Mandatory)][string]$OutDir,
    [string[]]$Steps = @('extend', 'clone', 'extend', 'external', 'extend', 'internal', 'extend'),
    [string]$Adapter = 'Open Source vGPU',
    [string[]]$Resolutions = @('1024x768', '640x480', '1280x800', '800x600')
)
$ErrorActionPreference = 'Stop'
$Steps = @($Steps | ForEach-Object { $_ -split ',' })
$Resolutions = @($Resolutions | ForEach-Object { $_ -split ',' })
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class DisplayChange {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct Device {
        public int cb;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceString;
        public int StateFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceID;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceKey;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DEVMODE {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmDeviceName;
        public ushort dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra; public uint dmFields;
        public int dmPositionX, dmPositionY; public uint dmDisplayOrientation, dmDisplayFixedOutput;
        public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmFormName;
        public ushort dmLogPixels; public uint dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
        public uint dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight;
    }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool EnumDisplayDevicesW(string device, uint index, ref Device data, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool EnumDisplaySettingsW(string device, int mode, ref DEVMODE data);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int ChangeDisplaySettingsExW(string device, ref DEVMODE data, IntPtr window, uint flags, IntPtr param);
    [DllImport("user32.dll")]
    public static extern int SetDisplayConfig(uint paths, IntPtr path, uint modes, IntPtr mode, uint flags);
}
'@
# SDC_TOPOLOGY_*; SDC_APPLY is 0x80.
$topology = @{ internal = 0x1; clone = 0x2; extend = 0x4; external = 0x8 }
New-Item -ItemType Directory -Force $OutDir | Out-Null

function Get-Displays {
    for ($index = 0; ; $index++) {
        $device = New-Object DisplayChange+Device
        $device.cb = [Runtime.InteropServices.Marshal]::SizeOf($device)
        # A plain $null would reach the string parameter as "".
        if (-not [DisplayChange]::EnumDisplayDevicesW([NullString]::Value, $index, [ref]$device, 0)) { break }
        if (-not ($device.StateFlags -band 1)) { continue }   # attached to the desktop
        $current = New-Object DisplayChange+DEVMODE
        $current.dmSize = [Runtime.InteropServices.Marshal]::SizeOf($current)
        [void][DisplayChange]::EnumDisplaySettingsW($device.DeviceName, -1, [ref]$current)
        $offered = @()
        for ($m = 0; ; $m++) {
            $mode = New-Object DisplayChange+DEVMODE
            $mode.dmSize = [Runtime.InteropServices.Marshal]::SizeOf($mode)
            if (-not [DisplayChange]::EnumDisplaySettingsW($device.DeviceName, $m, [ref]$mode)) { break }
            if ($mode.dmBitsPerPel -eq 32) { $offered += "$($mode.dmPelsWidth)x$($mode.dmPelsHeight)@$($mode.dmDisplayFrequency)" }
        }
        [pscustomobject]@{ Name = $device.DeviceName; Adapter = $device.DeviceString
            Primary = [bool]($device.StateFlags -band 4)
            Mode = "$($current.dmPelsWidth)x$($current.dmPelsHeight)@$($current.dmDisplayFrequency)"
            Offered = @($offered | Select-Object -Unique) -join ' ' }
    }
}
function Show-Displays($List) {
    foreach ($d in $List) {
        "  $($d.Name) '$($d.Adapter)' primary=$($d.Primary) mode=$($d.Mode) offered=$($d.Offered)"
    }
}

'start:'
$initial = @(Get-Displays)
if (-not $initial) { throw 'no attached display found' }
Show-Displays $initial
$failed = 0
$number = 0
foreach ($step in $Steps) {
    $number++
    if (-not $topology.ContainsKey($step)) { throw "unknown step $step" }
    $result = [DisplayChange]::SetDisplayConfig(0, [IntPtr]::Zero, 0, [IntPtr]::Zero, 0x80 -bor $topology[$step])
    Start-Sleep 8
    "step $number $step SetDisplayConfig=$result dwm=$((Get-Process dwm | ForEach-Object Id) -join ',')"
    $displays = @(Get-Displays)
    Show-Displays $displays
    if ($result -ne 0) { $failed++; continue }
    $ours = @($displays | Where-Object { $_.Adapter -like "$Adapter*" })
    if (-not $ours) { '  vGPU output not attached: nothing to check'; continue }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\check_desktop_updates.ps1" `
        -Display $ours[0].Name -OutDir "$OutDir\step$number-$step" | ForEach-Object { "  $_" }
    if ($LASTEXITCODE -ne 0) { $failed++ }
}
"Steps=$($Steps.Count) Failed=$failed"

# DISP_CHANGE_SUCCESSFUL is 0, DISP_CHANGE_BADMODE is -2.
'resolution requests:'
foreach ($display in Get-Displays) {
    "  $($display.Name) '$($display.Adapter)' current=$($display.Mode) offered=$($display.Offered)"
    foreach ($size in $Resolutions) {
        $width, $height = $size -split 'x'
        if ($display.Mode -like "${size}@*") { continue }
        $current = New-Object DisplayChange+DEVMODE
        $current.dmSize = [Runtime.InteropServices.Marshal]::SizeOf($current)
        [void][DisplayChange]::EnumDisplaySettingsW($display.Name, -1, [ref]$current)
        # A second reading, so that changing the request leaves $current intact.
        $wanted = New-Object DisplayChange+DEVMODE
        $wanted.dmSize = [Runtime.InteropServices.Marshal]::SizeOf($wanted)
        [void][DisplayChange]::EnumDisplaySettingsW($display.Name, -1, [ref]$wanted)
        $wanted.dmPelsWidth = [uint32]$width; $wanted.dmPelsHeight = [uint32]$height
        $wanted.dmFields = 0x180000   # DM_PELSWIDTH | DM_PELSHEIGHT
        $tested = [DisplayChange]::ChangeDisplaySettingsExW($display.Name, [ref]$wanted, [IntPtr]::Zero, 2, [IntPtr]::Zero)
        $applied = [DisplayChange]::ChangeDisplaySettingsExW($display.Name, [ref]$wanted, [IntPtr]::Zero, 0, [IntPtr]::Zero)
        Start-Sleep 5
        $now = (Get-Displays | Where-Object Name -eq $display.Name).Mode
        "    $size CDS_TEST=$tested apply=$applied now=$now dwm=$((Get-Process dwm | ForEach-Object Id) -join ',')"
        if ($applied -eq 0 -and $now -like "${size}@*") {
            $ours = @(Get-Displays | Where-Object { $_.Adapter -like "$Adapter*" })
            if ($ours) {
                & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\check_desktop_updates.ps1" `
                    -Display $ours[0].Name -OutDir "$OutDir\resolution-$size" | ForEach-Object { "      $_" }
                if ($LASTEXITCODE -ne 0) { $failed++ }
            }
            $current.dmFields = 0x180000
            "    restore=$([DisplayChange]::ChangeDisplaySettingsExW($display.Name, [ref]$current, [IntPtr]::Zero, 0, [IntPtr]::Zero))"
            Start-Sleep 5
        }
    }
}
"Failed=$failed"
if ($failed) { 'FAIL'; exit 1 }
'PASS'
