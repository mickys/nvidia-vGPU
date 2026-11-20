param(
    [Parameter(Mandatory)][string]$ExpectedHash,
    [Parameter(Mandatory)][string]$Display,
    [Parameter(Mandatory)][int]$BudgetMs,
    [Parameter(Mandatory)][int]$WatchdogMs,
    [string]$RunDirectory = $PSScriptRoot
)
$ErrorActionPreference = 'Stop'
$exe = Join-Path $RunDirectory 'osvgpu-desktop-paint.exe'
$result = Join-Path $RunDirectory 'result.frames'
$status = [ordered]@{
    executable = $exe
    sha256 = $null
    session_id = (Get-Process -Id $PID).SessionId
    probe_pid = $null
    process_status = $null
    watchdog_expired = $false
    error = $null
}
$lock = $null
$probe = $null
try {
    # Deny writes and renames from the hash check through child exit.
    $lock = [IO.File]::Open($exe, 'Open', 'Read', 'Read')
    $status.sha256 = (Get-FileHash -InputStream $lock -Algorithm SHA256).Hash
    if ($status.sha256 -ne $ExpectedHash) { throw 'Probe SHA-256 mismatch' }
    $probe = Start-Process -FilePath $exe -ArgumentList @($Display, $BudgetMs, ('"{0}"' -f $result)) `
        -WorkingDirectory $RunDirectory -PassThru -NoNewWindow `
        -RedirectStandardOutput (Join-Path $RunDirectory 'stdout.log') `
        -RedirectStandardError (Join-Path $RunDirectory 'stderr.log')
    $status.probe_pid = $probe.Id
    # Retain a process handle so a fast exit still has a readable exit code.
    $null = $probe.Handle
    if (-not $probe.WaitForExit($WatchdogMs)) {
        $status.watchdog_expired = $true
    }
} catch {
    $status.error = $_.Exception.Message
} finally {
    if ($null -ne $probe) {
        try {
            if (-not $probe.HasExited) {
                try { $probe.Kill() } catch { if (-not $probe.HasExited) { throw } }
            }
            if (-not $probe.WaitForExit(5000)) { throw 'Probe exit could not be confirmed' }
            $status.process_status = $probe.ExitCode
        } catch {
            $status.error = $_.Exception.Message
        } finally {
            $probe.Dispose()
        }
    }
    if ($null -ne $lock) { $lock.Dispose() }
    $pending = Join-Path $RunDirectory 'probe-status.tmp'
    $status | ConvertTo-Json -Compress | Set-Content -LiteralPath $pending -Encoding UTF8
    Move-Item -LiteralPath $pending -Destination (Join-Path $RunDirectory 'probe-status.json')
}
# Task status describes the wrapper. Probe and watchdog results are in the file.
if ($null -ne $status.error) { exit 1 }
exit 0
