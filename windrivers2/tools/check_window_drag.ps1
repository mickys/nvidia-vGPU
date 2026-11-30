# SPDX-License-Identifier: MIT
# Repeats the DWM soak's title-bar drag of a classic window (charmap) and records,
# for each attempt, where it breaks: does the window answer, is the press point
# its title bar, does the injected cursor and button state arrive, does the
# window's thread enter the move loop, and does the window move. Run as the
# logged-on user.
#
#   check_window_drag.ps1 [-Attempts 20] [-Method setcursor|sendinput] [-Settle 800]
#
# setcursor: SetCursorPos for each position plus mouse_event, as the soak does.
# sendinput: SendInput with absolute virtual-desktop coordinates for every event.
# -Settle: milliseconds between bringing the window forward and pressing.
param(
    [int]$Attempts = 20,
    [ValidateSet('setcursor', 'sendinput')][string]$Method = 'setcursor',
    [int]$Settle = 800
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Drag {
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] public struct ThreadInfo {
        public int cbSize, flags;
        public IntPtr active, focus, capture, menuOwner, moveSize, caret;
        public Rect caretRect;
    }
    [StructLayout(LayoutKind.Sequential)] public struct MouseInput {
        public int dx, dy; public uint data, flags, time; public IntPtr extra;
    }
    [StructLayout(LayoutKind.Sequential)] public struct Input { public uint type; public MouseInput mouse; }
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr w, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr w);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr w, out Rect r);
    [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(Point p);
    [DllImport("user32.dll")] public static extern IntPtr GetAncestor(IntPtr w, uint flags);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr w, out uint process);
    [DllImport("user32.dll")] public static extern bool IsHungAppWindow(IntPtr w);
    [DllImport("user32.dll")] public static extern bool GetGUIThreadInfo(uint thread, ref ThreadInfo info);
    [DllImport("user32.dll", SetLastError = true)] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern bool GetCursorPos(out Point p);
    [DllImport("user32.dll")] public static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, uint data, UIntPtr extra);
    [DllImport("user32.dll", SetLastError = true)] public static extern uint SendInput(uint count, Input[] inputs, int size);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeoutW(IntPtr w, uint message, IntPtr wp, IntPtr lp, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
    // Returns the number of events accepted (1) or 0.
    public static uint Send(uint flags, int x, int y) {
        var input = new Input[1];
        input[0].type = 0;
        input[0].mouse.flags = flags;
        if ((flags & 0x8000) != 0) {   // ABSOLUTE over the virtual desktop
            int left = GetSystemMetrics(76), top = GetSystemMetrics(77);
            int width = GetSystemMetrics(78), height = GetSystemMetrics(79);
            input[0].mouse.dx = (int)(((x - left) * 65535L + (width - 1) / 2) / (width - 1));
            input[0].mouse.dy = (int)(((y - top) * 65535L + (height - 1) / 2) / (height - 1));
        }
        return SendInput(1, input, Marshal.SizeOf(typeof(Input)));
    }
}
'@
[void][Drag]::SetProcessDPIAware()

# Latency of WM_NULL in milliseconds, or -1 when it does not answer within a second.
function Get-Answer([IntPtr]$Window) {
    $result = [IntPtr]::Zero
    $clock = [Diagnostics.Stopwatch]::StartNew()
    if ([Drag]::SendMessageTimeoutW($Window, 0, [IntPtr]::Zero, [IntPtr]::Zero, 2, 1000, [ref]$result) -eq [IntPtr]::Zero) { return -1 }
    [int]$clock.ElapsedMilliseconds
}
function Get-Hit([IntPtr]$Window, [int]$X, [int]$Y) {
    $result = [IntPtr]::Zero
    $point = [IntPtr]((($Y -band 0xffff) -shl 16) -bor ($X -band 0xffff))
    if ([Drag]::SendMessageTimeoutW($Window, 0x84, [IntPtr]::Zero, $point, 2, 1000, [ref]$result) -eq [IntPtr]::Zero) { return -1 }
    [int]$result
}
function Get-Loop([uint32]$Thread) {
    $info = New-Object Drag+ThreadInfo
    $info.cbSize = [Runtime.InteropServices.Marshal]::SizeOf($info)
    if (-not [Drag]::GetGUIThreadInfo($Thread, [ref]$info)) { return 'unknown' }
    "movesize=$([int][bool]($info.flags -band 2)) capture=$([int]($info.capture -ne [IntPtr]::Zero))"
}
function Move-Pointer([int]$X, [int]$Y) {
    if ($Method -eq 'setcursor') {
        $set = [Drag]::SetCursorPos($X, $Y)
        [Drag]::mouse_event(0x0001, 0, 0, 0, [UIntPtr]::Zero)
        return [int]$set
    }
    [int][Drag]::Send(0xC001, $X, $Y)   # MOVE | VIRTUALDESK | ABSOLUTE
}
function Set-Button([bool]$Down) {
    $flag = if ($Down) { 0x0002 } else { 0x0004 }
    if ($Method -eq 'setcursor') { [Drag]::mouse_event($flag, 0, 0, 0, [UIntPtr]::Zero) }
    else { [void][Drag]::Send($flag, 0, 0) }
}

"Method=$Method Settle=$Settle screens=" + (([Windows.Forms.Screen]::AllScreens | ForEach-Object { "$($_.DeviceName):$($_.Bounds)" }) -join ' ')
$failed = 0
for ($attempt = 1; $attempt -le $Attempts; $attempt++) {
    $app = Start-Process charmap.exe -PassThru
    try {
        $deadline = (Get-Date).AddSeconds(30)
        do { Start-Sleep -Milliseconds 250; $app.Refresh() } while ($app.MainWindowHandle -eq 0 -and (Get-Date) -lt $deadline)
        $window = $app.MainWindowHandle
        if ($window -eq 0) { "attempt $attempt no window"; $failed++; continue }
        [void]$app.WaitForInputIdle(30000)
        $prompt = 0; $clock = [Diagnostics.Stopwatch]::StartNew()
        while ($prompt -lt 4 -and $clock.Elapsed.TotalSeconds -lt 30) {
            $answer = Get-Answer $window
            if ($answer -ge 0 -and $answer -lt 100) { $prompt++ } else { $prompt = 0 }
            Start-Sleep -Milliseconds 250
        }
        $owner = [uint32]0
        $thread = [Drag]::GetWindowThreadProcessId($window, [ref]$owner)
        $area = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
        [void][Drag]::SetWindowPos($window, [IntPtr](-1), $area.Left + 20, $area.Top + 20, 0, 0, 0x0001)
        [void][Drag]::SetForegroundWindow($window)
        Start-Sleep -Milliseconds $Settle
        $before = New-Object Drag+Rect; [void][Drag]::GetWindowRect($window, [ref]$before)
        $x = $before.Left + 120; $y = $before.Top + 12
        $point = New-Object Drag+Point; $point.X = $x; $point.Y = $y
        $covered = [Drag]::GetAncestor([Drag]::WindowFromPoint($point), 2) -ne $window
        $hit = Get-Hit $window $x $y            # 2 is the title bar (HTCAPTION)
        $foreground = [Drag]::GetForegroundWindow() -eq $window
        $hung = [Drag]::IsHungAppWindow($window)
        $answer = Get-Answer $window
        $accepted = Move-Pointer $x $y
        Start-Sleep -Milliseconds 200
        $at = New-Object Drag+Point; [void][Drag]::GetCursorPos([ref]$at)
        $cursorAtPress = "$($at.X),$($at.Y)"
        Set-Button $true
        Start-Sleep -Milliseconds 100
        $downState = [int](([Drag]::GetAsyncKeyState(1) -band 0x8000) -ne 0)
        $loopAtPress = Get-Loop $thread
        $off = 0; $loopMid = ''; $answerMid = 0; $rect = New-Object Drag+Rect
        for ($i = 1; $i -le 160; $i++) {
            $a = $i / 160.0 * 4 * [Math]::PI
            $dx = [int](90 * $i / 160 + 60 * [Math]::Sin($a)); $dy = [int](60 * $i / 160 + 40 * (1 - [Math]::Cos($a)))
            $accepted += Move-Pointer ($x + $dx) ($y + $dy)
            Start-Sleep -Milliseconds 16
            [void][Drag]::GetCursorPos([ref]$at)
            if ([Math]::Abs($at.X - ($x + $dx)) -gt 2 -or [Math]::Abs($at.Y - ($y + $dy)) -gt 2) { $off++ }
            if ($i -eq 40) { $loopMid = Get-Loop $thread; $answerMid = Get-Answer $window }
        }
        Set-Button $false
        Start-Sleep -Milliseconds 500
        $after = New-Object Drag+Rect; [void][Drag]::GetWindowRect($window, [ref]$after)
        $moved = ($after.Left - $before.Left) -ge 45 -and ($after.Top - $before.Top) -ge 25
        if (-not $moved) { $failed++ }
        "attempt $attempt moved=$([int]$moved) origin=$($before.Left),$($before.Top) end=$($after.Left),$($after.Top) hit=$hit covered=$([int]$covered) foreground=$([int]$foreground) hung=$([int]$hung) answer_ms=$answer press[cursor=$cursorAtPress want=$x,$y buttondown=$downState $loopAtPress] mid[$loopMid answer_ms=$answerMid] cursor_off=$off/160 accepted=$accepted/161"
    } finally {
        if (-not $app.HasExited) { Stop-Process -Id $app.Id -Force }
        Start-Sleep -Milliseconds 500
    }
}
"Attempts=$Attempts Method=$Method Settle=$Settle Failed=$failed"
