# Stop the session armed by upload_trace_arm.ps1 and sum its events (SYSTEM).
# One line per process, operation and whether the GPU had used the destination.
# "waits" counts operations of 1 ms or more: a copy of a few hundred KiB takes
# less, so these waited for the GPU or for the kernel.
$ErrorActionPreference = 'Stop'
$dir = 'C:\ProgramData\osvgpu'
$ErrorActionPreference = 'Continue'
& logman.exe stop osvgpu-upload -ets 2>&1 | Out-Null
$ErrorActionPreference = 'Stop'
$etl = (Get-ChildItem "$dir\upload*.etl" | Sort-Object LastWriteTime | Select-Object -Last 1).FullName
& tracerpt.exe $etl -o "$dir\upload.csv" -of CSV -y | Out-Null
$pattern = 'osvgpu-upload-v1 op=(\S+) us=(\d+) w=(\d+) h=(\d+) bytes=(\d+) fmt=(\d+) dst_usage=(\d+) dst_bind=(0x[0-9a-f]+) dst_gpu=(\d) src_usage=(-?\d+) src_gpu=(\d) status=(0x[0-9a-f]+) dst_flags=(0x[0-9a-f]+) src_flags=(0x[0-9a-f]+) dst_primary=(\d) src_primary=(\d) exe=([^",]+)'
$rows = New-Object System.Collections.Generic.List[object]
foreach ($line in [IO.File]::ReadLines("$dir\upload.csv")) {
    if ($line -match $pattern) {
        $rows.Add([pscustomobject]@{ op = $matches[1]; us = [long]$matches[2]; area = [long]$matches[3] * [long]$matches[4]
            fmt = [int]$matches[6]; dstUsage = [int]$matches[7]; bind = $matches[8]; dstGpu = $matches[9]
            srcUsage = [int]$matches[10]; status = $matches[12]; layout = "dst_flags=$($matches[13]) src_flags=$($matches[14]) primaries=$($matches[15]),$($matches[16])"
            exe = $matches[17].Trim() })
    }
}
function Sum($group) {
    $us = @($group | ForEach-Object us | Sort-Object)
    $waited = @($us | Where-Object { $_ -ge 1000 })
    'n={0} total_ms={1:N1} median_us={2} p95_us={3} max_us={4} waits={5} wait_ms={6:N1}' -f $us.Count,
        (($us | Measure-Object -Sum).Sum / 1000), $us[[int][math]::Floor(($us.Count - 1) * 0.5)],
        $us[[int][math]::Floor(($us.Count - 1) * 0.95)], $us[-1], $waited.Count,
        (($waited | Measure-Object -Sum).Sum / 1000)
}
"EVENTS $($rows.Count) from $etl"
"driver $((Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*').DriverVersion)"
if (-not $rows.Count) { return }
'--- by operation and destination (dst_usage 0 default, 2 dynamic, 3 staging; dst_gpu: used by the GPU before)'
$rows | Group-Object { "$($_.op) dst_usage=$($_.dstUsage) src_usage=$($_.srcUsage) dst_gpu=$($_.dstGpu)" } |
    Sort-Object Name | ForEach-Object { "$($_.Name): $(Sum $_.Group)" }
'--- by process and operation'
$rows | Group-Object { "$($_.exe) $($_.op) dst_gpu=$($_.dstGpu)" } | Sort-Object Name |
    ForEach-Object { "$($_.Name): $(Sum $_.Group)" }
'--- updates and copies into textures the GPU had used, by format and bind flags'
$rows | Where-Object { $_.dstGpu -eq '1' -and $_.op -in 'update', 'copy' } |
    Group-Object { "$($_.op) fmt=$($_.fmt) bind=$($_.bind)" } | Sort-Object Count -Descending |
    ForEach-Object { "$($_.Name): $(Sum $_.Group)" }
'--- time in waits by process, all operations'
$rows | Where-Object { $_.us -ge 1000 } | Group-Object exe | ForEach-Object {
    '{0}: waits={1} wait_ms={2:N1}' -f $_.Name, $_.Count, (($_.Group | Measure-Object us -Sum).Sum / 1000) } | Sort-Object
'--- copies and Present locks by surface layout'
$rows | Where-Object { $_.op -like 'copy*' -or $_.op -eq 'present-wait' } |
    Group-Object { "$($_.exe) $($_.op) $($_.layout)" } | Sort-Object Count -Descending |
    Select-Object -First 24 | ForEach-Object { "$($_.Name): $(Sum $_.Group)" }
'--- failed operations'
$rows | Where-Object { $_.status -ne '0x00000000' } | Group-Object { "$($_.op) $($_.status) $($_.exe)" } |
    ForEach-Object { "$($_.Count)x $($_.Name)" }
