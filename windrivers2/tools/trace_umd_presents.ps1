# SPDX-License-Identifier: MIT
# Records every Present and DXGI Blt callback of the OSVGPU user-mode driver while a load runs in the
# desktop session, and summarises them per process. Run elevated (for example as SYSTEM through the
# guest agent). Only processes started with OSVGPU_PRESENT_TRACE=1 are recorded: set it as a machine
# variable and cold boot to include dwm.exe and the shell.
#
#   trace_umd_presents.ps1 -OutDir W:\run\trace1 -Command 'W:\run\load.cmd' [-User micky] [-TimeoutSeconds 150]
#
# A DXGI Blt record is the driver's CPU copy path. A Present record with dst_requested=1 hands the
# runtime a destination allocation (a blt present); dst_requested=0 names the source only.
param(
    [Parameter(Mandatory)][string]$OutDir,
    [Parameter(Mandatory)][string]$Command,
    [string]$User = 'micky',
    [int]$TimeoutSeconds = 150
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
if (Test-Path $OutDir) { throw "OutDir exists: $OutDir" }
New-Item -ItemType Directory $OutDir | Out-Null
& icacls $OutDir /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null

$names = @{}
function Note-Processes { Get-Process | ForEach-Object { $names[[int64]$_.Id] = $_.ProcessName } }
$dwm = @(Get-Process dwm | Where-Object { $_.Modules.ModuleName -contains 'osvgpu-wddm-umd.dll' })
"DwmWithOsvgpuUmd=$($dwm.Count) pids=$($dwm.Id -join ',')"

# cmd /c strips the outermost quotes when there are more than two, so add a pair for it to strip.
$argument = '/c ""{0}" > "{1}\load.log" 2>&1"' -f $Command, $OutDir
$task = 'osvgpu-present-trace-' + [guid]::NewGuid().ToString('N')
$action = New-ScheduledTaskAction -Execute 'cmd.exe' -Argument $argument
$principal = New-ScheduledTaskPrincipal -UserId $User -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName $task -Action $action -Principal $principal | Out-Null
$session = 'osvgpupresent'
& logman.exe start $session -p '{922f7743-a85b-4eb7-8eed-918618c46065}' 0xffffffffffffffff 0xff -bs 64 -nb 32 128 -o "$OutDir\present.etl" -ets | Out-Null
if ($LASTEXITCODE -ne 0) { throw "logman start $LASTEXITCODE" }
try {
    Start-ScheduledTask -TaskName $task
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do { Start-Sleep 1; Note-Processes } while ((Get-ScheduledTask -TaskName $task).State -eq 'Running' -and (Get-Date) -lt $deadline)
    "LoadStillRunning=$((Get-ScheduledTask -TaskName $task).State -eq 'Running')"
} finally {
    & logman.exe stop $session -ets | Out-Null
    Unregister-ScheduledTask -TaskName $task -Confirm:$false
}
'--- load'
Get-Content "$OutDir\load.log"
& tracerpt.exe "$OutDir\present.etl" -o "$OutDir\present.csv" -of CSV -y | Out-Null

$frequency = [double][Diagnostics.Stopwatch]::Frequency
$records = foreach ($line in Get-Content "$OutDir\present.csv" | Select-String 'osvgpu-present-v2') {
    $text = $line.Line
    if ($text -notmatch 'callback=(\w+) qpc=(\d+),(\d+) hr=(0x\w+) flags=(0x\w+) sub=\S+ src=(\d+x\d+),\S+ dst=(\d+x\d+),\S+ runtime_called=(\d).*?dst_requested=(\d)') { continue }
    $m = $Matches
    # Column 10 of the tracerpt CSV is the logging process ID, in hexadecimal.
    $process = [Convert]::ToInt64(($text -split ',')[9].Trim(), 16)
    [pscustomobject]@{
        Process = $process; Callback = $m[1]; Us = ([double]$m[3] - [double]$m[2]) * 1e6 / $frequency
        Status = $m[4]; Flags = $m[5]; Source = $m[6]; Destination = $m[7]; RuntimeCalled = $m[8]; Requested = $m[9]
    }
}
'--- presents'
"QpcFrequency=$frequency Records=$(@($records).Count)"
$records | Group-Object Process, Callback, Flags, Source, Destination, Requested, Status | ForEach-Object {
    $sorted = @($_.Group.Us | Sort-Object)
    $first = $_.Group[0]
    $name = $names[$first.Process]
    if (-not $name) { $name = '?' }
    '{0} pid={1} callback={2} flags={3} src={4} dst={5} dst_requested={6} hr={7} n={8} median_us={9:N1} p95_us={10:N1}' -f
        $name, $first.Process, $first.Callback, $first.Flags, $first.Source, $first.Destination,
        $first.Requested, $first.Status, $sorted.Count, $sorted[[int][math]::Floor(($sorted.Count - 1) * 0.5)],
        $sorted[[int][math]::Floor(($sorted.Count - 1) * 0.95)]
}
