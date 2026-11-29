# Guest, in the logged-on user's desktop session (scheduled task, interactive).
# Mode watch: poll until the shell answers, so "usable desktop" has a timestamp.
# Mode load: idle, window drag and Start open/close phases with DWM frame counters.
param([ValidateSet('watch', 'load')][string]$Mode = 'watch',
      [string]$Out = 'W:\desktop-baseline\desktop.jsonl', [int]$Seconds = 150,
      [int]$IdleSeconds = 30, [int]$DragSeconds = 15, [int]$StartCycles = 8)
$ErrorActionPreference = 'Continue'
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
Remove-Item $Out -Force -ErrorAction SilentlyContinue
function Emit($record) {
    $record['utc'] = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
    Add-Content -Path $Out -Value ($record | ConvertTo-Json -Compress -Depth 4) -Encoding Ascii
}
Emit @{ event = 'probe_start'; mode = $Mode }
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class Desk {
    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    public struct Timing {
        public uint cbSize; public uint refreshNum; public uint refreshDen; public ulong qpcRefreshPeriod;
        public uint composeNum; public uint composeDen; public ulong qpcVBlank; public ulong cRefresh;
        public uint cDXRefresh; public ulong qpcCompose; public ulong cFrame; public uint cDXPresent;
        public ulong cRefreshFrame; public ulong cFrameSubmitted; public uint cDXPresentSubmitted;
        public ulong cFrameConfirmed; public uint cDXPresentConfirmed; public ulong cRefreshConfirmed;
        public uint cDXRefreshConfirmed; public ulong cFramesLate; public uint cFramesOutstanding;
        public ulong cFrameDisplayed; public ulong qpcFrameDisplayed; public ulong cRefreshFrameDisplayed;
        public ulong cFrameComplete; public ulong qpcFrameComplete; public ulong cFramePending;
        public ulong qpcFramePending; public ulong cFramesDisplayed; public ulong cFramesComplete;
        public ulong cFramesPending; public ulong cFramesAvailable; public ulong cFramesDropped;
        public ulong cFramesMissed; public ulong cRefreshNextDisplayed; public ulong cRefreshNextPresented;
        public ulong cRefreshesDisplayed; public ulong cRefreshesPresented; public ulong cRefreshStarted;
        public ulong cPixelsReceived; public ulong cPixelsDrawn; public ulong cBuffersEmpty;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct Device {
        public int cb;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceString;
        public int StateFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceID;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceKey;
    }
    [DllImport("dwmapi.dll")] public static extern int DwmGetCompositionTimingInfo(IntPtr hwnd, ref Timing info);
    [DllImport("dwmapi.dll")] public static extern int DwmIsCompositionEnabled(out bool enabled);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern bool EnumDisplayDevices(string name, int index, ref Device device, int flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, IntPtr w, IntPtr l, uint flags, uint ms, out IntPtr result);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, IntPtr extra);
    public static double Ping(string cls) {
        IntPtr h = FindWindow(cls, null);
        if (h == IntPtr.Zero) return -1;
        var watch = System.Diagnostics.Stopwatch.StartNew();
        IntPtr result;
        // SMTO_ABORTIFHUNG, 1 s limit
        if (SendMessageTimeout(h, 0, IntPtr.Zero, IntPtr.Zero, 2, 1000, out result) == IntPtr.Zero) return -2;
        return watch.Elapsed.TotalMilliseconds;
    }
    public static string Frames() {
        Timing t = new Timing();
        t.cbSize = (uint)Marshal.SizeOf(typeof(Timing));
        int hr = DwmGetCompositionTimingInfo(IntPtr.Zero, ref t);
        if (hr != 0) return "hr=0x" + hr.ToString("x8");
        return t.cFrame + "," + t.cRefresh + "," + t.refreshNum + "," + t.refreshDen;
    }
    public static string Foreground() {
        uint pid; IntPtr h = GetForegroundWindow();
        if (h == IntPtr.Zero) return "";
        GetWindowThreadProcessId(h, out pid);
        try { return System.Diagnostics.Process.GetProcessById((int)pid).ProcessName; } catch { return ""; }
    }
}
'@
$displays = @()
for ($i = 0; $i -lt 8; $i++) {
    $d = New-Object Desk+Device
    $d.cb = [Runtime.InteropServices.Marshal]::SizeOf($d)
    # PowerShell turns $null into "" for a string argument; the API needs NULL.
    if (-not [Desk]::EnumDisplayDevices([NullString]::Value, $i, [ref]$d, 0)) { break }
    if ($d.StateFlags -band 1) { $displays += "$($d.DeviceName)|$($d.DeviceString)|primary=$([bool]($d.StateFlags -band 4))" }
}
Emit @{ event = 'displays'; attached = $displays }

function ShellState {
    $composition = $false
    $null = [Desk]::DwmIsCompositionEnabled([ref]$composition)
    return @{
        tray_ms = [math]::Round([Desk]::Ping('Shell_TrayWnd'), 1)
        progman_ms = [math]::Round([Desk]::Ping('Progman'), 1)
        start_host = [bool](Get-Process StartMenuExperienceHost -ErrorAction SilentlyContinue)
        dwm_pid = @(Get-Process dwm -ErrorAction SilentlyContinue | ForEach-Object Id)
        composition = $composition
        frames = [Desk]::Frames()
        foreground = [Desk]::Foreground()
    }
}

if ($Mode -eq 'watch') {
    $watch = [Diagnostics.Stopwatch]::StartNew()
    while ($watch.Elapsed.TotalSeconds -lt $Seconds) {
        $state = ShellState; $state['event'] = 'sample'; Emit $state
        Start-Sleep -Milliseconds 500
    }
    Emit @{ event = 'probe_end' }
    return
}

function Phase($name, $edge) { Emit @{ event = 'phase'; name = $name; edge = $edge; frames = [Desk]::Frames(); dwm_pid = @(Get-Process dwm -ErrorAction SilentlyContinue | ForEach-Object Id) } }

Phase 'idle' 'begin'
Start-Sleep -Seconds $IdleSeconds
Phase 'idle' 'end'

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$form = New-Object Windows.Forms.Form
$form.Text = 'desktop-baseline drag'
$form.StartPosition = 'Manual'
$form.Location = New-Object Drawing.Point(40, 40)
$form.Size = New-Object Drawing.Size(480, 320)
$form.BackColor = [Drawing.Color]::SteelBlue
$form.TopMost = $true
$form.Show()
[Windows.Forms.Application]::DoEvents()
Start-Sleep -Seconds 2
Phase 'drag' 'begin'
$watch = [Diagnostics.Stopwatch]::StartNew()
$moves = 0; $gaps = New-Object Collections.Generic.List[double]; $last = 0.0
while ($watch.Elapsed.TotalSeconds -lt $DragSeconds) {
    $angle = $watch.Elapsed.TotalSeconds * 2.5
    $x = [int](160 + 140 * [math]::Cos($angle)); $y = [int](120 + 100 * [math]::Sin($angle))
    # SWP_NOSIZE | SWP_NOACTIVATE
    $null = [Desk]::SetWindowPos($form.Handle, [IntPtr](-1), $x, $y, 0, 0, 0x11)
    [Windows.Forms.Application]::DoEvents()
    $moves++
    $now = $watch.Elapsed.TotalMilliseconds; $gaps.Add($now - $last); $last = $now
    Start-Sleep -Milliseconds 8
}
Phase 'drag' 'end'
$sorted = $gaps | Sort-Object
Emit @{ event = 'drag'; moves = $moves; seconds = [math]::Round($watch.Elapsed.TotalSeconds, 2)
        move_gap_ms_p50 = [math]::Round($sorted[[int]($sorted.Count * 0.5)], 1)
        move_gap_ms_p95 = [math]::Round($sorted[[int]($sorted.Count * 0.95)], 1)
        move_gap_ms_max = [math]::Round($sorted[$sorted.Count - 1], 1) }
$form.Close()
Start-Sleep -Seconds 2

Phase 'start' 'begin'
for ($i = 0; $i -lt $StartCycles; $i++) {
    $before = [Desk]::Foreground()
    [Desk]::keybd_event(0x5B, 0, 0, [IntPtr]::Zero); [Desk]::keybd_event(0x5B, 0, 2, [IntPtr]::Zero)
    $watch = [Diagnostics.Stopwatch]::StartNew(); $latency = -1; $seen = ''
    while ($watch.Elapsed.TotalMilliseconds -lt 5000) {
        $seen = [Desk]::Foreground()
        if ($seen -match 'StartMenuExperienceHost|SearchHost') { $latency = $watch.Elapsed.TotalMilliseconds; break }
        Start-Sleep -Milliseconds 5
    }
    Emit @{ event = 'start_open'; cycle = $i; latency_ms = [math]::Round($latency, 1); before = $before; after = $seen }
    Start-Sleep -Milliseconds 1500
    [Desk]::keybd_event(0x1B, 0, 0, [IntPtr]::Zero); [Desk]::keybd_event(0x1B, 0, 2, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 1500
}
Phase 'start' 'end'
Emit @{ event = 'probe_end' }
