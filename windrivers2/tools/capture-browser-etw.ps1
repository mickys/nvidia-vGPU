# Run elevated in a separate terminal. Launch and close the browser normally
# from the interactive user session while this script owns the trace.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory)][string]$LossReader,
    [string]$LaunchReceiptDirectory,
    [switch]$NativePayload
)
$ErrorActionPreference = 'Stop'
$reader = (Get-Item -LiteralPath $LossReader).FullName
if (Test-Path -LiteralPath $OutputDirectory) { throw 'Use a new trace directory' }
$out = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
$etl = Join-Path $out 'kernel.etl'
$kernel = Join-Path $out 'kernel.xml.txt'
$ci = Join-Path $out 'ci.xml.txt'
$ciEvtx = Join-Path $out 'ci.evtx'
$session = 'OSVGPU-browser-' + [Guid]::NewGuid().ToString('N')
$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToUniversalTime()
$channel = 'Microsoft-Windows-CodeIntegrity/Operational'
$log = Get-WinEvent -ListLog $channel
if (!$log.IsEnabled) { throw "Disabled event channel: $channel" }
function Get-CiBookmark {
    $event = Get-WinEvent -LogName $channel -MaxEvents 1 -ErrorAction Stop
    return [ordered]@{ record = [long]$event.RecordId; utc = $event.TimeCreated.ToUniversalTime().ToString('o') }
}
$ciBefore = if ($LaunchReceiptDirectory) { Get-CiBookmark }
"ETL=$etl KernelXML=$kernel CodeIntegrityXML=$ci"
$startLog = Join-Path $out 'start.txt'
$stopLog = Join-Path $out 'stop.txt'
$provider = '{22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716}'
& logman.exe start $session -ets -p $provider 0x50 4 -bs 64 -nb 32 128 `
    -f bin -max 128 -o $etl > $startLog
if ($LASTEXITCODE -ne 0) { throw "ETW start failed. See $startLog" }
try {
    $start = [datetime]::UtcNow
    $null = Read-Host 'Launch the stock browser as the interactive user, run the workload, close it, then press Enter'
    $end = [datetime]::UtcNow
} finally {
    & logman.exe stop $session -ets > $stopLog
    if ($LASTEXITCODE -ne 0) { throw "ETW stop failed. See $stopLog" }
}
$ciAfter = $null
$ciBeforeOnBoot = $ciBefore -and
    ([datetime]$ciBefore.utc).ToUniversalTime() -ge $boot -and
    ([datetime]$ciBefore.utc).ToUniversalTime() -le $start
if ($ciBeforeOnBoot) {
    for ($attempt = 0; $attempt -lt 30; $attempt++) {
        $candidate = Get-CiBookmark
        $candidateTime = ([datetime]$candidate.utc).ToUniversalTime()
        if ($candidate.record -gt $ciBefore.record -and
            $candidateTime -ge $end -and $candidateTime -le [datetime]::UtcNow) {
            $ciAfter = $candidate
            break
        }
        Start-Sleep -Seconds 1
    }
}

$file = Get-Item -LiteralPath $etl
$loss = & $reader $etl
if ($LASTEXITCODE -ne 0) { throw 'Could not read finalized ETL loss counters' }
$counters = $loss | ConvertFrom-Json
if ($NativePayload) {
    $native = Join-Path $out 'native-payload.jsonl'
    $processInfo = [Diagnostics.ProcessStartInfo]::new()
    $processInfo.FileName = $reader
    $processInfo.Arguments = '--payload-records "' + $etl + '"'
    $processInfo.UseShellExecute = $false
    $processInfo.RedirectStandardOutput = $true
    $processInfo.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($processInfo)
    try {
        $stream = [IO.File]::Create($native)
        try { $process.StandardOutput.BaseStream.CopyTo($stream) } finally { $stream.Dispose() }
        $errorText = $process.StandardError.ReadToEnd()
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) { throw "Native TDH replay failed: $errorText" }
    } finally { $process.Dispose() }
    $nativeLines = @(Get-Content -LiteralPath $native)
    if ($nativeLines.Count -lt 2) { throw 'Native TDH replay is incomplete' }
    $nativeSummary = $nativeLines[-1] | ConvertFrom-Json
    if ($nativeSummary.type -cne 'etl_summary' -or
        $nativeSummary.provider_records -ne $counters.provider_records -or
        $nativeSummary.events_lost -ne $counters.events_lost -or
        $nativeSummary.buffers_lost -ne $counters.buffers_lost -or
        $nativeSummary.buffers_written -ne $counters.buffers_written -or
        $nativeLines.Count -ne ($counters.provider_records + 1)) {
        throw 'Native TDH replay disagrees with finalized ETL counters'
    }
}
$encoding = [Text.UTF8Encoding]::new($false)
function Write-Events($filename, [scriptblock]$query, [switch]$AllowEmpty) {
    $writer = [IO.StreamWriter]::new($filename, $false, $encoding)
    $count = 0
    try {
        & $query | ForEach-Object {
            $xml = $_.ToXml()
            if ($xml -match '[\r\n]') { throw 'Multiline Event XML cannot be exported losslessly as one record per line' }
            $writer.WriteLine($xml)
            $count++
        }
    } catch {
        if (!$AllowEmpty -or $count -ne 0 -or $_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound,*') {
            throw
        }
    } finally {
        $writer.Dispose()
    }
    $count
}
$kernelCount = Write-Events $kernel { Get-WinEvent -Path $etl -Oldest }
$ciWindowStart = $start.AddSeconds(-30)
$ciWindowEnd = $end.AddSeconds(30)
$xpath = "*[System[TimeCreated[@SystemTime >= '$($ciWindowStart.ToString('o'))' and @SystemTime <= '$($ciWindowEnd.ToString('o'))']]]"
if ($LaunchReceiptDirectory -and $ciAfter) {
    $xpath = "*[System[EventRecordID >= $($ciBefore.record) and EventRecordID <= $($ciAfter.record)]]"
}
& wevtutil.exe epl $channel $ciEvtx /q:$xpath /ow:false
if ($LASTEXITCODE -ne 0) { throw 'Code Integrity EVTX export failed' }
$ciCount = Write-Events $ci { Get-WinEvent -Path $ciEvtx -Oldest } -AllowEmpty
if ((Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToUniversalTime() -ne $boot) {
    throw 'Boot changed during capture'
}
$manifest = [ordered]@{
    computer=$env:COMPUTERNAME; boot=$boot.ToString('o'); logger=$session
    start=$start.ToString('o'); end=$end.ToString('o')
    events_lost=$counters.events_lost; buffers_lost=$counters.buffers_lost
    buffers_written=$counters.buffers_written; provider_records=$counters.provider_records
    size_limited=($file.Length -ge (127MB))
    kernel_records=$kernelCount; ci_records=$ciCount; ci_xpath=$xpath
    etl_sha256=(Get-FileHash -LiteralPath $etl -Algorithm SHA256).Hash.ToLowerInvariant()
    ci_evtx_sha256=(Get-FileHash -LiteralPath $ciEvtx -Algorithm SHA256).Hash.ToLowerInvariant()
    kernel_sha256=(Get-FileHash -LiteralPath $kernel -Algorithm SHA256).Hash.ToLowerInvariant()
    ci_sha256=(Get-FileHash -LiteralPath $ci -Algorithm SHA256).Hash.ToLowerInvariant()
}
if ($NativePayload) {
    $manifest['native_payload_sha256'] = (Get-FileHash -LiteralPath $native -Algorithm SHA256).Hash.ToLowerInvariant()
}
$manifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out 'capture.json') -Encoding UTF8
if ($file.Length -ge (127MB) -or $counters.events_lost -ne 0 -or $counters.buffers_lost -ne 0) {
    throw 'Trace may be truncated or lost events. Preserve the capture for diagnosis.'
}
if ($LaunchReceiptDirectory) {
    if (!$ciBeforeOnBoot) { throw 'No pre-launch CI bookmark on this boot; capture retained without a journal' }
    if (!$ciAfter) { throw 'No CI event after launch; capture retained without a complete journal' }
    $receiptPath = Join-Path (Get-Item -LiteralPath $LaunchReceiptDirectory).FullName 'launch-receipt.json'
    $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
    Copy-Item -LiteralPath $receiptPath -Destination (Join-Path $out 'launch-receipt.json') -ErrorAction Stop
    if ($receipt.source -cne 'Win32_Process snapshot before workload' -or
        $receipt.root.session -ne $receipt.worker.session -or
        $receipt.worker.parent -ne $receipt.root.pid -or
        [datetime]$receipt.observed_utc -lt $start -or
        [datetime]$receipt.observed_utc -gt $end) { throw 'Invalid independent launch receipt' }
    [ordered]@{
        computer = $env:COMPUTERNAME; boot = $boot.ToString('o')
        start = $start.ToString('o'); end = $end.ToString('o')
        logger = $session; session = $receipt.root.session
        root = [ordered]@{ pid = $receipt.root.pid; create_time = $receipt.root.create_time; image = $receipt.root.image }
        worker = [ordered]@{ pid = $receipt.worker.pid; create_time = $receipt.worker.create_time; image = $receipt.worker.image }
        ci_before = $ciBefore; ci_after = $ciAfter
        receipt_sha256 = (Get-FileHash -LiteralPath (Join-Path $out 'launch-receipt.json') -Algorithm SHA256).Hash.ToLowerInvariant()
    } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $out 'launch.json') -Encoding UTF8
}
