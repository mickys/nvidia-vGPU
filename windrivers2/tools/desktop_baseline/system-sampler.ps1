# Guest, as SYSTEM: one JSON line per interval with CPU use per process name, disk
# activity and the dwm.exe process ids. Started as soon as the guest agent answers.
param([string]$Out = 'W:\desktop-baseline\system.jsonl', [int]$Seconds = 200, [int]$IntervalMs = 1000)
$ErrorActionPreference = 'SilentlyContinue'
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
Remove-Item $Out -Force
$disk = $null; $bytes = $null; $total = $null
try {
    $total = New-Object System.Diagnostics.PerformanceCounter('Processor', '% Processor Time', '_Total')
    $disk = New-Object System.Diagnostics.PerformanceCounter('PhysicalDisk', '% Idle Time', '_Total')
    $bytes = New-Object System.Diagnostics.PerformanceCounter('PhysicalDisk', 'Disk Bytes/sec', '_Total')
    $null = $total.NextValue(); $null = $disk.NextValue(); $null = $bytes.NextValue()
} catch {}
$previous = @{}
$watch = [Diagnostics.Stopwatch]::StartNew()
$last = 0.0
while ($watch.Elapsed.TotalSeconds -lt $Seconds) {
    Start-Sleep -Milliseconds $IntervalMs
    $now = @{}; $delta = @{}; $dwm = @()
    foreach ($p in [Diagnostics.Process]::GetProcesses()) {
        $name = $p.ProcessName
        if ($name -eq 'Idle') { continue }
        if ($name -eq 'dwm') { $dwm += $p.Id }
        $cpu = $null
        try { $cpu = $p.TotalProcessorTime.TotalMilliseconds } catch {}
        if ($null -eq $cpu) { continue }
        $key = "$($p.Id)/$name"
        $now[$key] = $cpu
        # A process first seen in this interval started during it: count all its time.
        $used = if ($previous.ContainsKey($key)) { $cpu - $previous[$key] } elseif ($last -gt 0) { $cpu } else { 0 }
        if ($used -gt 0) { $delta[$name] = [double]$delta[$name] + $used }
    }
    $previous = $now
    $elapsed = $watch.Elapsed.TotalMilliseconds
    $interval = $elapsed - $last
    $last = $elapsed
    $top = [ordered]@{}
    $delta.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 8 | ForEach-Object { $top[$_.Key] = [int]$_.Value }
    $record = [ordered]@{
        utc = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
        interval_ms = [int]$interval
        cpu_percent = if ($total) { [math]::Round($total.NextValue(), 1) } else { $null }
        disk_busy_percent = if ($disk) { [math]::Round([math]::Max(0, 100 - $disk.NextValue()), 1) } else { $null }
        disk_mb_per_s = if ($bytes) { [math]::Round($bytes.NextValue() / 1MB, 2) } else { $null }
        dwm_ms = [int]$delta['dwm']
        explorer_ms = [int]$delta['explorer']
        dwm_pids = @($dwm)
        top_ms = $top
    }
    Add-Content -Path $Out -Value ($record | ConvertTo-Json -Compress -Depth 4) -Encoding Ascii
}
