# SPDX-License-Identifier: MIT
# Checks that small desktop updates accumulate on screen. A compositor that flips
# redraws only what changed into alternating buffers, so a buffer handled wrongly
# shows up as older squares that go missing from some frames. A borderless window
# gains one square at a time; screen captures of it must match the expected image
# exactly. Run as the logged-on user, on the desktop that holds the display.
#
#   check_desktop_updates.ps1 -Display '\\.\DISPLAY2' -OutDir W:\run\updates
param(
    [string]$Display = '\\.\DISPLAY2',
    [Parameter(Mandatory)][string]$OutDir
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
public static class DesktopCheck {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    // Pixels whose colour differs; alpha is not part of a screen capture.
    public static int Differences(Bitmap a, Bitmap b) {
        var area = new Rectangle(0, 0, a.Width, a.Height);
        BitmapData x = a.LockBits(area, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        BitmapData y = b.LockBits(area, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        int count = a.Width * a.Height, different = 0;
        int[] p = new int[count], q = new int[count];
        Marshal.Copy(x.Scan0, p, 0, count);
        Marshal.Copy(y.Scan0, q, 0, count);
        a.UnlockBits(x); b.UnlockBits(y);
        for (int i = 0; i < count; ++i)
            if ((p[i] & 0xffffff) != (q[i] & 0xffffff)) ++different;
        return different;
    }
}
'@
[void][DesktopCheck]::SetProcessDPIAware()
$screen = [Windows.Forms.Screen]::AllScreens | Where-Object DeviceName -eq $Display
if (-not $screen) { throw "no display $Display" }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$width = 640; $height = 480
$expected = New-Object Drawing.Bitmap $width, $height, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
$canvas = [Drawing.Graphics]::FromImage($expected)
$canvas.Clear([Drawing.Color]::FromArgb(255, 24, 40, 56))

$form = New-Object Windows.Forms.Form
$form.FormBorderStyle = 'None'
$form.StartPosition = 'Manual'
$form.TopMost = $true
$form.ShowInTaskbar = $false
$left = $screen.Bounds.X + 40; $top = $screen.Bounds.Y + 40
$form.Add_Paint({ param($sender, $paint) $paint.Graphics.DrawImageUnscaled($expected, 0, 0) })
$form.Show()
$form.SetBounds($left, $top, $width, $height)

function Wait-Composed([int]$Milliseconds) {
    $until = [Diagnostics.Stopwatch]::StartNew()
    do { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 10 } while ($until.ElapsedMilliseconds -lt $Milliseconds)
}
$shot = New-Object Drawing.Bitmap $width, $height, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
$screenGraphics = [Drawing.Graphics]::FromImage($shot)
$script:captures = 0; $script:bad = 0; $script:worst = 0
function Test-Screen([string]$When) {
    $screenGraphics.CopyFromScreen($left, $top, 0, 0, $shot.Size)
    $different = [DesktopCheck]::Differences($shot, $expected)
    $script:captures++
    if ($different) {
        $script:bad++
        if ($different -gt $script:worst) {
            $script:worst = $different
            $shot.Save("$OutDir\worst.png")
        }
        "mismatch $When pixels=$different"
    }
}

Wait-Composed 1500
Test-Screen 'initial'
for ($step = 0; $step -lt 64; $step++) {
    $x = ($step % 8) * 80 + 8; $y = [Math]::Floor($step / 8) * 60 + 6
    $square = New-Object Drawing.Rectangle $x, $y, 64, 48
    $colour = [Drawing.Color]::FromArgb(255, (40 + 3 * $step), (220 - 3 * $step), (($step * 37) % 256))
    $brush = New-Object Drawing.SolidBrush $colour
    $canvas.FillRectangle($brush, $square)
    $brush.Dispose()
    $form.Invalidate($square)
    $form.Update()
    Wait-Composed 150
    Test-Screen "step $step"
}
# Nothing changes now; every later composition must still show the same image.
for ($again = 0; $again -lt 20; $again++) {
    Wait-Composed 37
    Test-Screen "idle $again"
}
$shot.Save("$OutDir\last.png")
$expected.Save("$OutDir\expected.png")
$form.Close()
"Display=$Display Captures=$script:captures Mismatched=$script:bad WorstPixels=$script:worst"
if ($script:bad) { 'FAIL'; exit 1 }
'PASS'
