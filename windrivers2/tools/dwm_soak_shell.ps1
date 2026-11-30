# SPDX-License-Identifier: MIT
# Shell use for the DWM soak check. Runs as the logged-on user in the console
# session (dwm_soak.py starts it from a scheduled task) and writes one JSON
# object per line: every step records whether it had its visible effect and
# which dwm.exe processes existed right after it.
param([int]$Seconds = 180, [Parameter(Mandatory=$true)][string]$Log)

$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Soak {
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct Point { public int X, Y; }
    [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] public static extern IntPtr GetAncestor(IntPtr window, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeout(IntPtr window, uint message,
        IntPtr wparam, IntPtr lparam, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll")] public static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, uint data, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
'@
Add-Type -AssemblyName System.Windows.Forms
[void][Soak]::SetProcessDPIAware()

# Milliseconds a window took to answer WM_NULL, or -1 if it did not within one
# second (SMTO_ABORTIFHUNG gives up at once on a window Windows calls hung).
function Measure-Window([IntPtr]$Window) {
    $result = [IntPtr]::Zero
    $clock = [Diagnostics.Stopwatch]::StartNew()
    if ([Soak]::SendMessageTimeout($Window, 0, [IntPtr]::Zero, [IntPtr]::Zero, 0x0002, 1000, [ref]$result) -eq [IntPtr]::Zero) {
        return -1
    }
    return [int]$clock.ElapsedMilliseconds
}

# The taskbar's answer time; -1 for no answer, -2 for no taskbar window. A
# healthy dwm.exe says nothing about a hung shell.
function Measure-Taskbar {
    $tray = [Soak]::FindWindow('Shell_TrayWnd', $null)
    if ($tray -eq [IntPtr]::Zero) { return -2 }
    return Measure-Window $tray
}

function Write-Step([string]$Step, [bool]$Ok, [string]$Detail) {
    # WMI, because the user may not open DWM's process to read its start time.
    $dwm = @(Get-CimInstance Win32_Process -Filter "Name='dwm.exe'" | ForEach-Object {
        @{ pid = [int]$_.ProcessId; start = $_.CreationDate.ToUniversalTime().ToString('o') } })
    $line = @{ time = (Get-Date).ToUniversalTime().ToString('o'); step = $Step; ok = $Ok
        detail = $Detail; taskbar_ms = (Measure-Taskbar); dwm = $dwm } | ConvertTo-Json -Compress -Depth 4
    Add-Content -LiteralPath $Log -Value $line -Encoding UTF8
}

function Send-Key([byte[]]$Keys) {
    foreach ($k in $Keys) { [Soak]::keybd_event($k, 0, 0, [UIntPtr]::Zero) }
    for ($i = $Keys.Length - 1; $i -ge 0; $i--) { [Soak]::keybd_event($Keys[$i], 0, 2, [UIntPtr]::Zero) }
}

function Get-ForegroundName {
    $owner = [uint32]0
    [void][Soak]::GetWindowThreadProcessId([Soak]::GetForegroundWindow(), [ref]$owner)
    $p = Get-Process -Id $owner -ErrorAction SilentlyContinue
    if ($p) { $p.ProcessName } else { '' }
}

# Waits until the foreground window belongs to one of the named processes.
function Wait-Foreground([string[]]$Names, [int]$Timeout = 15) {
    $deadline = (Get-Date).AddSeconds($Timeout)
    do {
        $name = Get-ForegroundName
        if ($Names -contains $name) { return $name }
        Start-Sleep -Milliseconds 250
    } while ((Get-Date) -lt $deadline)
    return $name
}

function Test-StartMenu {
    $shell = 'StartMenuExperienceHost', 'SearchHost'
    Send-Key 0x5B
    $seen = Wait-Foreground $shell
    Start-Sleep -Seconds 2
    Send-Key 0x1B
    Write-Step 'start' ($shell -contains $seen) $seen
    Start-Sleep -Seconds 1
}

function Test-Search {
    Send-Key 0x5B, 0x53   # Win+S
    $seen = Wait-Foreground 'SearchHost'
    Start-Sleep -Seconds 1
    foreach ($c in 'NOTEPAD'.ToCharArray()) { Send-Key ([byte]$c); Start-Sleep -Milliseconds 120 }
    Start-Sleep -Seconds 2
    Send-Key 0x1B
    Send-Key 0x1B
    Write-Step 'search' ($seen -eq 'SearchHost') $seen
    Start-Sleep -Seconds 1
}

function Test-Settings {
    Start-Process 'ms-settings:display'
    $names = 'SystemSettings', 'ApplicationFrameHost'
    $seen = Wait-Foreground $names 40
    Start-Sleep -Seconds 4
    $ok = ($names -contains $seen) -and [bool](Get-Process SystemSettings -ErrorAction SilentlyContinue)
    Write-Step 'settings' $ok $seen
    if ($names -contains (Get-ForegroundName)) { Send-Key 0x12, 0x73 }   # Alt+F4
    # The next step must not start under a window that is still closing.
    $deadline = (Get-Date).AddSeconds(20)
    while ($names -contains (Get-ForegroundName) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
    Start-Sleep -Seconds 2
}

# Drags a classic window by its title bar with the real mouse, on every
# attached screen in turn, so DWM composes the moving window on each adapter.
function Test-Drag {
    $app = Start-Process charmap.exe -PassThru
    try {
        $deadline = (Get-Date).AddSeconds(30)
        do { Start-Sleep -Milliseconds 250; $app.Refresh() } while ($app.MainWindowHandle -eq 0 -and (Get-Date) -lt $deadline)
        $window = $app.MainWindowHandle
        if ($window -eq 0) { Write-Step 'drag' $false 'no window'; return }
        # A starting application cannot enter the move loop while its thread is
        # busy. Drag only once it answers promptly, and record how long that took.
        $clock = [Diagnostics.Stopwatch]::StartNew()
        [void]$app.WaitForInputIdle(30000)
        $prompt = 0
        while ($prompt -lt 4 -and $clock.Elapsed.TotalSeconds -lt 30) {
            $answer = Measure-Window $window
            if ($answer -ge 0 -and $answer -lt 100) { $prompt++ } else { $prompt = 0 }
            Start-Sleep -Milliseconds 250
        }
        $ready = [int]$clock.ElapsedMilliseconds
        foreach ($screen in [System.Windows.Forms.Screen]::AllScreens) {
            $area = $screen.WorkingArea
            # Topmost without resizing, then bring forward.
            [void][Soak]::SetWindowPos($window, [IntPtr](-1), $area.Left + 20, $area.Top + 20, 0, 0, 0x0001)
            [void][Soak]::SetForegroundWindow($window)
            Start-Sleep -Milliseconds 800
            $before = New-Object Soak+Rect
            [void][Soak]::GetWindowRect($window, [ref]$before)
            $x = $before.Left + 120
            $y = $before.Top + 12
            # Press only on our own title bar: wait for anything covering it to go.
            $point = New-Object Soak+Point
            $point.X = $x
            $point.Y = $y
            $deadline = (Get-Date).AddSeconds(15)
            while (($hit = [Soak]::GetAncestor([Soak]::WindowFromPoint($point), 2)) -ne $window -and (Get-Date) -lt $deadline) {
                [void][Soak]::SetWindowPos($window, [IntPtr](-1), 0, 0, 0, 0, 0x0003)
                Start-Sleep -Milliseconds 250
            }
            if ($hit -ne $window) {
                $owner = [uint32]0
                [void][Soak]::GetWindowThreadProcessId($hit, [ref]$owner)
                Write-Step 'drag' $false ("screen={0} title bar covered by {1}" -f $screen.DeviceName,
                    (Get-Process -Id $owner -ErrorAction SilentlyContinue).ProcessName)
                continue
            }
            [void][Soak]::SetCursorPos($x, $y)
            Start-Sleep -Milliseconds 200
            [Soak]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
            $moves = 0
            $far = 0
            $rect = New-Object Soak+Rect
            for ($i = 1; $i -le 160; $i++) {
                # Two loops of a 120x80 ellipse, ending 90 right and 60 down.
                $a = $i / 160.0 * 4 * [Math]::PI
                $dx = [int](90 * $i / 160 + 60 * [Math]::Sin($a))
                $dy = [int](60 * $i / 160 + 40 * (1 - [Math]::Cos($a)))
                [void][Soak]::SetCursorPos($x + $dx, $y + $dy)
                [Soak]::mouse_event(0x0001, 0, 0, 0, [UIntPtr]::Zero)
                Start-Sleep -Milliseconds 16
                [void][Soak]::GetWindowRect($window, [ref]$rect)
                $d = [Math]::Abs($rect.Left - $before.Left)
                if ($d -gt $far) { $far = $d }
                $moves++
            }
            [Soak]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
            Start-Sleep -Milliseconds 500
            $after = New-Object Soak+Rect
            [void][Soak]::GetWindowRect($window, [ref]$after)
            $moved = ($after.Left - $before.Left) -ge 45 -and ($after.Top - $before.Top) -ge 25
            Write-Step 'drag' $moved ("screen={0} origin={1},{2} end={3},{4} reach={5} moves={6} ready_ms={7}" -f
                $screen.DeviceName, $before.Left, $before.Top, $after.Left, $after.Top, $far, $moves, $ready)
        }
    } finally {
        if (-not $app.HasExited) { Stop-Process -Id $app.Id -Force }
    }
}

Write-Step 'begin' $true ("user={0} session={1} screens={2}" -f $env:USERNAME,
    (Get-Process -Id $PID).SessionId,
    (([System.Windows.Forms.Screen]::AllScreens | ForEach-Object { "$($_.DeviceName):$($_.Bounds)" }) -join ' '))
$end = (Get-Date).AddSeconds($Seconds)
$cycle = 0
do {
    $cycle++
    foreach ($test in 'Test-StartMenu', 'Test-Search', 'Test-Settings', 'Test-Drag') {
        try { & $test } catch { Write-Step $test $false "$_" }
    }
} while ((Get-Date) -lt $end)
Write-Step 'end' $true "cycles=$cycle"
