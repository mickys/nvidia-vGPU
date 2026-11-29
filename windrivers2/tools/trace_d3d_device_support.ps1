# Guest, as SYSTEM. Runs osvgpu-api-probe.exe in the logged-on user's session
# while tracing image loads, so each Direct3D path shows its HRESULT and whether
# the runtime ever loaded the osvgpu user-mode driver. Also prints the adapter
# capabilities the miniport recorded.
param([Parameter(Mandatory)][string]$Probe, [string]$Work = 'C:\ProgramData\d3d-support',
      [string[]]$Modes = @('d3d11', 'd3d9', 'd3d12'))
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
New-Item -ItemType Directory -Force $Work | Out-Null
icacls $Work /grant 'Users:(OI)(CI)M' | Out-Null
$user = "$env:COMPUTERNAME\micky"
$runner = Join-Path $Work 'run-probes.ps1'
@"
foreach (`$mode in '$($Modes -join "','")') {
    `$p = Start-Process -FilePath '$Probe' -ArgumentList `$mode -PassThru -Wait -NoNewWindow ``
        -RedirectStandardOutput "$Work\`$mode.stdout" -RedirectStandardError "$Work\`$mode.stderr"
    "`$mode `$(`$p.Id) `$(`$p.ExitCode)" | Add-Content '$Work\pids.txt'
}
'done' | Set-Content '$Work\done.txt'
"@ | Set-Content -Encoding ASCII $runner
Remove-Item "$Work\pids.txt", "$Work\done.txt", "$Work\images.etl" -Force -ErrorAction SilentlyContinue

# Microsoft-Windows-Kernel-Process, WINEVENT_KEYWORD_IMAGE.
logman.exe start d3dsupport -ets -o "$Work\images.etl" -p '{22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}' 0x40 5 -bs 256 -nb 32 128 | Out-Null
if ($LASTEXITCODE) { throw 'logman start failed' }
try {
    $action = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File $runner"
    $principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
    Register-ScheduledTask -TaskName D3DSupport -Action $action -Principal $principal -Force | Out-Null
    Start-ScheduledTask -TaskName D3DSupport
    for ($i = 0; $i -lt 180 -and -not (Test-Path "$Work\done.txt"); $i++) { Start-Sleep -Seconds 1 }
} finally {
    logman.exe stop d3dsupport -ets | Out-Null
    Unregister-ScheduledTask -TaskName D3DSupport -Confirm:$false -ErrorAction SilentlyContinue
}
if (-not (Test-Path "$Work\done.txt")) { throw 'probes did not finish in 180 s' }

$driver = Get-CimInstance Win32_VideoController | Where-Object PNPDeviceID -like 'PCI\VEN_10DE*'
"Driver=$($driver.DriverVersion) Code=$($driver.ConfigManagerErrorCode)"
# 5 is ImageLoad, 6 is ImageUnload; -Oldest keeps the order they happened in.
$events = @(Get-WinEvent -Path "$Work\images.etl" -Oldest -FilterXPath '*[System[(EventID=5 or EventID=6)]]' | ForEach-Object {
    $data = @{}; foreach ($d in ([xml]$_.ToXml()).Event.EventData.Data) { $data[$d.Name] = $d.'#text' }
    [pscustomobject]@{ Pid = [int]$data.ProcessID; Image = Split-Path -Leaf $data.ImageName; Loaded = $_.Id -eq 5 }
})
$loads = @($events | Where-Object Loaded)
"ImageLoadEvents=$($loads.Count)"
foreach ($line in Get-Content "$Work\pids.txt") {
    $mode, $processId, $exit = $line.Split(' ')
    "== $mode pid=$processId exit=$exit"
    Get-Content "$Work\$mode.stdout" | Where-Object { $_ -notmatch '^\s*$' }
    $images = @($loads | Where-Object Pid -eq ([int]$processId) | ForEach-Object Image)
    "LoadedImages=$($images.Count) graphics=" + (($images | Where-Object { $_ -match 'osvgpu|d3d9|d3d10|d3d11|d3d12|dxcore|warp|vkd3d' } | Sort-Object -Unique) -join ',')
    "OsvgpuUmdLoaded=$([bool]($images -contains 'osvgpu-wddm-umd.dll'))"
    "Order=" + (@($events | Where-Object { $_.Pid -eq [int]$processId -and $_.Image -match 'osvgpu|^d3d12|d3d9\.dll|d3d11\.dll' } |
        ForEach-Object { $(if ($_.Loaded) { '+' } else { '-' }) + $_.Image }) -join ' ')
}
'== miniport capability records'
$records = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters' -ErrorAction SilentlyContinue
foreach ($name in 'DriverCapsWddmVersionTrace', 'DriverCapsVirtualAddressingTrace', 'DriverCapsGpuMmuTrace', 'NodeMetadataGpuMmuSupportedTrace') {
    "$name=$(if ($records -and $null -ne $records.$name) { $records.$name } else { 'absent' })"
}
