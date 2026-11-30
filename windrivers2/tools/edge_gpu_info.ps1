# SPDX-License-Identifier: MIT
# Edge's own GPU report (DevTools SystemInfo.getInfo): the GL version, renderer,
# extension list, maximum MSAA samples and driver bug workarounds that its
# built-in ANGLE and GPU process derived. Edge links ANGLE into msedge.dll, so
# no libEGL.dll can be probed from outside. Run as the logged-on user. To compare
# adapters use the same arguments with --use-angle=d3d11-warp. A GPU process
# that crashes is replaced by a fallback one, so pass --disable-gpu-compositing
# --disable-gpu-rasterization when Skia cannot start on the adapter under test.
#
#   edge_gpu_info.ps1 -OutDir W:\run\gpu -EdgeArguments '--use-angle=d3d11 --use-adapter-luid=0,12345'
param(
    [Parameter(Mandatory)][string]$OutDir,
    [string]$EdgeArguments = '',
    [int]$Port = 9223
)
$ErrorActionPreference = 'Stop'
$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
New-Item -ItemType Directory -Force $OutDir | Out-Null
$profileDir = Join-Path $OutDir ('profile' + (Get-Random))
$arguments = @("--user-data-dir=`"$profileDir`"", '--no-first-run', '--no-default-browser-check',
    "--remote-debugging-port=$Port", '--remote-allow-origins=*') + (-split $EdgeArguments) + @('about:blank')
Start-Process -FilePath $edge -ArgumentList $arguments
try {
    $ws = $null
    for ($i = 0; $i -lt 40 -and -not $ws; $i++) {
        Start-Sleep -Milliseconds 500
        try { $ws = (Invoke-RestMethod -UseBasicParsing "http://127.0.0.1:$Port/json/version" -TimeoutSec 2).webSocketDebuggerUrl } catch {}
    }
    if (-not $ws) { throw 'no DevTools endpoint' }
    Start-Sleep 4
    $client = New-Object Net.WebSockets.ClientWebSocket
    $none = [Threading.CancellationToken]::None
    $client.ConnectAsync([Uri]$ws, $none).Wait()
    $request = [Text.Encoding]::UTF8.GetBytes('{"id":1,"method":"SystemInfo.getInfo"}')
    $client.SendAsync((New-Object ArraySegment[byte] -ArgumentList @(,$request)), 'Text', $true, $none).Wait()
    $buffer = New-Object byte[] 65536
    $text = New-Object IO.MemoryStream
    do {
        $task = $client.ReceiveAsync((New-Object ArraySegment[byte] -ArgumentList @(,$buffer)), $none)
        if (-not $task.Wait(15000)) { throw 'DevTools answer timeout' }
        $text.Write($buffer, 0, $task.Result.Count)
    } until ($task.Result.EndOfMessage)
    [IO.File]::WriteAllBytes((Join-Path $OutDir 'sysinfo.json'), $text.ToArray())
    "bytes=$($text.Length)"
} finally {
    Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" |
        Where-Object { $_.CommandLine -and $_.CommandLine.Contains($profileDir) } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}
