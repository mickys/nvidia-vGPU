# SPDX-License-Identifier: MIT
# Runs Microsoft Edge on tests/desktop_browser_probe.html and checks what reaches
# the screen. Reports the modules of Edge's GPU process (which adapter's
# user-mode driver it loaded) and the WebGL renderer, and requires every checked
# block to match, within 2 per colour channel, in repeated screen captures. Run
# as the logged-on user.
#
#   check_desktop_browser.ps1 -Page W:\run\desktop_browser_probe.html -OutDir W:\run\edge
#       [-Display '\\.\DISPLAY2'] [-Seconds 25] [-ExtraArguments '--use-adapter-luid=0,12345']
param(
    [Parameter(Mandatory)][string]$Page,
    [Parameter(Mandatory)][string]$OutDir,
    [string]$Display = '',    # a screen's device name; empty: the primary screen
    [int]$Seconds = 25,
    [string]$ExtraArguments = ''
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
public static class BrowserCheck {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    static int[] Pixels(Bitmap image) {
        var data = image.LockBits(new Rectangle(0, 0, image.Width, image.Height),
            ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        var pixels = new int[image.Width * image.Height];
        Marshal.Copy(data.Scan0, pixels, 0, pixels.Length);
        image.UnlockBits(data);
        return pixels;
    }
    // Top-left pixel of the first 20x20 block of the colour, or (-1,-1).
    public static Point Find(Bitmap image, int rgb) {
        var p = Pixels(image);
        for (int y = 0; y + 20 <= image.Height; ++y)
            for (int x = 0; x + 20 <= image.Width; ++x) {
                if ((p[y * image.Width + x] & 0xffffff) != rgb) continue;
                bool block = true;
                for (int j = 0; block && j < 20; ++j)
                    for (int i = 0; block && i < 20; ++i)
                        block = (p[(y + j) * image.Width + x + i] & 0xffffff) == rgb;
                if (block) return new Point(x, y);
            }
        return new Point(-1, -1);
    }
    // Pixels in the rectangle that are further than tolerance from the colour.
    public static int Wrong(Bitmap image, Rectangle area, int rgb, int tolerance) {
        var p = Pixels(image);
        int wrong = 0;
        for (int y = area.Top; y < area.Bottom; ++y)
            for (int x = area.Left; x < area.Right; ++x) {
                if (x < 0 || y < 0 || x >= image.Width || y >= image.Height) { ++wrong; continue; }
                int c = p[y * image.Width + x];
                if (Math.Abs(((c >> 16) & 255) - ((rgb >> 16) & 255)) > tolerance ||
                    Math.Abs(((c >> 8) & 255) - ((rgb >> 8) & 255)) > tolerance ||
                    Math.Abs((c & 255) - (rgb & 255)) > tolerance) ++wrong;
            }
        return wrong;
    }
}
'@
[void][BrowserCheck]::SetProcessDPIAware()
if (-not $Display) { $Display = [Windows.Forms.Screen]::PrimaryScreen.DeviceName }
$screen = [Windows.Forms.Screen]::AllScreens | Where-Object DeviceName -eq $Display
if (-not $screen) { throw "no display $Display" }
$edge = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe",
          "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $edge) { throw 'msedge.exe not found' }
"Edge=$((Get-Item $edge).VersionInfo.ProductVersion)"
New-Item -ItemType Directory -Force $OutDir | Out-Null
$userData = Join-Path $OutDir 'profile'
$bounds = $screen.Bounds
$arguments = @("--user-data-dir=`"$userData`"", '--no-first-run', '--no-default-browser-check',
    '--disable-features=msEdgeWelcomePage', "--window-position=$($bounds.X),$($bounds.Y)",
    "--window-size=$($bounds.Width),$($bounds.Height - 60)",
    "--app=$(([Uri]$Page).AbsoluteUri)")
if ($ExtraArguments) { $arguments += -split $ExtraArguments }
Start-Process -FilePath $edge -ArgumentList $arguments
function Get-ProbeProcesses {
    @(Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" |
        Where-Object { $_.CommandLine -and $_.CommandLine.Contains($userData) })
}
try {
    Start-Sleep $Seconds
    $title = @(Get-Process msedge -ErrorAction SilentlyContinue | Where-Object MainWindowTitle -like 'OSVGPU-BROWSER*' |
        ForEach-Object MainWindowTitle) | Select-Object -First 1
    "Title=$title"
    $gpu = @(Get-ProbeProcesses | Where-Object CommandLine -like '*--type=gpu-process*')
    "GpuProcesses=$($gpu.Count)"
    foreach ($process in $gpu) {
        $modules = @((Get-Process -Id $process.ProcessId).Modules | ForEach-Object ModuleName |
            Where-Object { $_ -match 'osvgpu|warp|swiftshader|vk_|libglesv2|d3d11\.dll' })
        "GpuModules=$($modules -join ',')"
        if ($process.CommandLine -match '--use-gl=(\S+)') { "UseGl=$($matches[1])" }
    }
    $shot = New-Object Drawing.Bitmap $bounds.Width, $bounds.Height, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [Drawing.Graphics]::FromImage($shot)
    # name, page rectangle, colour, tolerance
    $blocks = @(
        @('red', 40, 40, 160, 120, 0xD03020, 2), @('green', 220, 40, 160, 120, 0x30B040, 2),
        @('blue', 400, 40, 160, 120, 0x2050D0, 2), @('layer', 40, 190, 160, 120, 0xF0C010, 2),
        @('webgl', 220, 190, 160, 120, 0x10C8A8, 2), @('background', 40, 340, 520, 80, 0x204060, 2))
    $bad = 0
    for ($capture = 0; $capture -lt 10; $capture++) {
        $graphics.CopyFromScreen($bounds.X, $bounds.Y, 0, 0, $shot.Size)
        if ($capture -eq 0) { $shot.Save("$OutDir\first.png") }
        $origin = [BrowserCheck]::Find($shot, 0xFF00FF)
        if ($origin.X -lt 0) { "capture $capture origin block not found"; $bad++; Start-Sleep -Milliseconds 300; continue }
        $wrong = foreach ($block in $blocks) {
            $area = New-Object Drawing.Rectangle ($origin.X + $block[1]), ($origin.Y + $block[2]), $block[3], $block[4]
            $count = [BrowserCheck]::Wrong($shot, $area, $block[5], $block[6])
            if ($count) { "$($block[0])=$count" }
        }
        if ($wrong) { "capture $capture origin=$($origin.X),$($origin.Y) wrong pixels: $($wrong -join ' ')"; $bad++; $shot.Save("$OutDir\bad.png") }
        Start-Sleep -Milliseconds 300
    }
    "Captures=10 Mismatched=$bad"
    if ($bad) { 'FAIL' } else { 'PASS' }
} finally {
    foreach ($process in Get-ProbeProcesses) { Stop-Process -Id $process.ProcessId -Force -ErrorAction SilentlyContinue }
}
if ($bad) { exit 1 }
