# SPDX-License-Identifier: MIT
# State of the desktop compositor since this boot, as one JSON object. Runs as
# SYSTEM through the guest agent (dwm.exe's modules need it).
$ErrorActionPreference = 'Continue'
$ProgressPreference = 'SilentlyContinue'
$os = Get-CimInstance Win32_OperatingSystem
$boot = $os.LastBootUpTime
$device = @(Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*')
$driver = @{}
if ($device.Count -eq 1) {
    $driver = @{ version = $device[0].DriverVersion; inf = $device[0].InfName
        code = (Get-PnpDeviceProperty -InstanceId $device[0].DeviceID -KeyName DEVPKEY_Device_ProblemCode).Data }
}
# DXGI adapter names by LUID, as the graphics kernel records them.
$luids = @{}
Get-ChildItem HKLM:\SOFTWARE\Microsoft\DirectX -ErrorAction SilentlyContinue | ForEach-Object {
    $p = Get-ItemProperty $_.PSPath
    if ($p.Description -and $null -ne $p.AdapterLuid) {
        $l = [uint64]$p.AdapterLuid
        $luids['luid_0x{0:x8}_0x{1:x8}' -f ($l -shr 32), ($l -band 0xffffffffL)] = $p.Description
    }
}
$counters = @((Get-Counter '\GPU Process Memory(*)\Total Committed', '\GPU Engine(*)\Running Time' `
    -ErrorAction SilentlyContinue).CounterSamples)
$dwm = @(Get-Process dwm -ErrorAction SilentlyContinue | ForEach-Object {
    $id = $_.Id
    $adapters = @{}
    foreach ($s in $counters | Where-Object { $_.InstanceName -like "pid_${id}_*" }) {
        if ($s.InstanceName -notmatch '(luid_0x[0-9a-f]{8}_0x[0-9a-f]{8})') { continue }
        $key = $matches[1]
        $name = if ($luids.ContainsKey($key)) { $luids[$key] } else { $key }
        if (-not $adapters.ContainsKey($name)) { $adapters[$name] = @{ committed = [int64]0; engine_time = [int64]0 } }
        if ($s.Path -like '*total committed') { $adapters[$name].committed += [int64]$s.CookedValue }
        else { $adapters[$name].engine_time += [int64]$s.CookedValue }
    }
    # The same source as the shell script, so start times compare exactly.
    $created = (Get-CimInstance Win32_Process -Filter "ProcessId=$id").CreationDate
    @{ pid = $id; session = $_.SessionId; start = $created.ToUniversalTime().ToString('o')
        cpu_seconds = [Math]::Round($_.CPU, 2)
        modules = @($_.Modules | Where-Object { $_.ModuleName -match '^(osvgpu|d3d10warp|dwmcore|d3d11)' } |
            ForEach-Object ModuleName)
        adapters = $adapters }
})
$faults = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; StartTime = $boot } -ErrorAction SilentlyContinue |
    ForEach-Object {
        $e = $_
        if ($e.ProviderName -eq 'Application Error' -and $e.Id -eq 1000) {
            @{ kind = 'crash'; time = $e.TimeCreated.ToUniversalTime().ToString('o'); app = [string]$e.Properties[0].Value
                module = [string]$e.Properties[3].Value; code = [string]$e.Properties[6].Value
                offset = [string]$e.Properties[7].Value }
        } elseif ($e.ProviderName -eq 'Application Hang') {
            @{ kind = 'hang'; time = $e.TimeCreated.ToUniversalTime().ToString('o'); app = [string]$e.Properties[0].Value
                type = [string]($e.Properties | ForEach-Object Value | Where-Object { $_ -is [string] -and $_ -match 'Quiesce|Cross|Unknown|Top' } | Select-Object -Last 1) }
        } elseif ($e.ProviderName -in 'Dwminit', 'Desktop Window Manager' -and
                  ($e.Level -in 1, 2, 3 -or $e.Message -match 'exited|fail|error')) {
            @{ kind = 'dwm-event'; time = $e.TimeCreated.ToUniversalTime().ToString('o'); app = 'dwm.exe'
                source = $e.ProviderName; id = $e.Id; message = ($e.Message -split "`n")[0].Trim() }
        }
    })
$system = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $boot } -ErrorAction SilentlyContinue |
    Where-Object { ($_.ProviderName -eq 'Display' -and $_.Id -eq 4101) -or
        ($_.ProviderName -eq 'Microsoft-Windows-WER-SystemErrorReporting' -and $_.Id -eq 1001) } |
    ForEach-Object { @{ time = $_.TimeCreated.ToUniversalTime().ToString('o'); source = $_.ProviderName; id = $_.Id } })
$live = @(Get-ChildItem C:\Windows\LiveKernelReports -Recurse -File -ErrorAction SilentlyContinue |
    Where-Object { $_.LastWriteTime -ge $boot } | ForEach-Object FullName)
@{ boot = $boot.ToUniversalTime().ToString('o'); now = (Get-Date).ToUniversalTime().ToString('o')
    driver = $driver; dwm = $dwm; faults = $faults; system = $system; live_kernel_reports = $live } |
    ConvertTo-Json -Compress -Depth 6
