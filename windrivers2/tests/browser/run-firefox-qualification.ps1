# Run in the interactive Windows console, using the normal stock Firefox policy.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Firefox,
    [Parameter(Mandatory)][string]$DesktopCollector,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$LaunchReceiptDirectory,
    [ValidateSet(1, 2)][int]$WebGL = 2,
    [ValidateRange(0, 600)][int]$ObserveExitSeconds = 0
)
$ErrorActionPreference = 'Stop'
$fox = (Get-Item -LiteralPath $Firefox).FullName
$collector = (Get-Item -LiteralPath $DesktopCollector).FullName
$workload = Join-Path $PSScriptRoot 'angle.html'
$sig = Get-AuthenticodeSignature -LiteralPath $fox
if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'CN=Mozilla Corporation,') {
    throw 'Firefox binary validation failed'
}
$out = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
$browserProfile = (New-Item -ItemType Directory -Path (Join-Path $out 'profile')).FullName
Get-FileHash -LiteralPath $fox, $collector, $workload | Export-Csv "$out\inputs.csv" -NoTypeInformation
(Get-Item -LiteralPath $fox).VersionInfo | Format-List FileVersion, ProductVersion |
    Out-File "$out\firefox-version.txt"
Add-Type -AssemblyName System.Windows.Forms,System.Drawing,UIAutomationClient,UIAutomationTypes
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class FirefoxQualificationDesktop {
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern uint QueryDosDevice(string name, StringBuilder target, int capacity);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] public static extern IntPtr GetThreadDpiAwarenessContext();
    [DllImport("user32.dll")] public static extern int GetAwarenessFromDpiAwarenessContext(IntPtr context);
    public static int DpiAwareness() { return GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()); }
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
}
'@
function Get-NtImage($dosPath) {
    $drive = [IO.Path]::GetPathRoot($dosPath).TrimEnd('\')
    $target = [Text.StringBuilder]::new(32768)
    if ([FirefoxQualificationDesktop]::QueryDosDevice($drive, $target, $target.Capacity) -eq 0) {
        throw "Cannot resolve NT image path: $dosPath"
    }
    return $target.ToString().Split([char]0)[0] + $dosPath.Substring($drive.Length)
}
[void][FirefoxQualificationDesktop]::SetProcessDPIAware()
$dpiAwareness = [FirefoxQualificationDesktop]::DpiAwareness()
if ($dpiAwareness -notin 1, 2) { throw 'Desktop capture requires a DPI-aware runner' }

function Save-Desktop($label) {
    $log = "$out\desktop-$label.log"
    & $collector > $log
    $exitCode = $LASTEXITCODE
    Set-Content "$out\desktop-$label.exit" $exitCode
    $lines = @(Get-Content -LiteralPath $log)
    if ($exitCode -ne 0 -or !$lines.Count -or $lines[-1] -cne 'evidence=complete') {
        throw "Incomplete desktop capture: $log"
    }
    $session = (Get-Process -Id $PID).SessionId
    if ($lines -cnotcontains "session=$session") { throw 'Desktop collector session mismatch' }
    return $lines
}

function Test-FirefoxProfileRoot($entry, $executable, $profilePattern) {
    return ($entry.ExecutablePath -eq $executable -and $entry.CommandLine -match $profilePattern -and
        $entry.CommandLine -notmatch '(?:^|\s)-contentproc(?:\s|$)')
}

function New-FirefoxProcessObservation($process) {
    if (!$process) { return }
    $record = [ordered]@{
        process = $process
        pid = $process.Id
        creationUtc = $null
        sessionId = $null
        handleRetained = $false
    }
    try {
        $null = $process.Handle
        $record.handleRetained = $true
    } catch {
        # An inaccessible handle cannot supply a process-exit observation.
    }
    try { $record.creationUtc = $process.StartTime.ToUniversalTime() } catch {}
    try { $record.sessionId = $process.SessionId } catch {}
    return $record
}

function Start-FirefoxObservedLauncher($executable, $arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new($executable, $arguments)
    $info.UseShellExecute = $false
    return New-FirefoxProcessObservation ([Diagnostics.Process]::Start($info))
}

function Test-FirefoxProcessLifetime($tracked, $entry) {
    if (!$tracked.handleRetained -or !$tracked.creationUtc -or !$entry.CreationDate -or
        $tracked.pid -ne $entry.ProcessId -or $null -eq $tracked.sessionId -or
        $tracked.sessionId -ne $entry.SessionId) { return $false }
    # CIM's creation timestamp is reported to microsecond precision.
    return [Math]::Abs(($tracked.creationUtc - $entry.CreationDate.ToUniversalTime()).Ticks) -lt 10
}

function Get-FirefoxExitObservation($tracked) {
    if (!$tracked) { return }
    $result = [ordered]@{
        pid = $tracked.pid
        creationUtc = if ($tracked.creationUtc) { $tracked.creationUtc.ToString('o') } else { $null }
        sessionId = $tracked.sessionId
        handleRetained = $tracked.handleRetained
        observedUtc = [DateTime]::UtcNow.ToString('o')
        status = 'unknown'
        reason = 'handle-unavailable'
        exitCode = $null
        exitUtc = $null
    }
    if (!$tracked.handleRetained) { return $result }
    try {
        if ($tracked.process.HasExited) {
            $result.exitCode = ([long]$tracked.process.ExitCode -band 0xffffffffL)
            $result.status = 'observed'
            $result.reason = $null
            try { $result.exitUtc = $tracked.process.ExitTime.ToUniversalTime().ToString('o') } catch {}
        } else {
            $result.reason = 'still-running'
        }
    } catch {
        $result.reason = 'exit-query-failed'
    }
    return $result
}

function Get-FirefoxProcessExits($launcher, $root, [int]$waitMilliseconds) {
    if (!$root) { $waitMilliseconds = 0 }
    $relation = 'no-root'
    if ($root) {
        $relation = if (!$launcher) { 'launcher-unavailable' }
            elseif ($root.pid -ne $launcher.pid) { 'distinct-launcher-and-root' }
            elseif ($launcher.creationUtc -and $root.creationUtc -eq $launcher.creationUtc) { 'same-process' }
            else { 'same-pid-lifetime-unconfirmed' }
    }
    $watch = [Diagnostics.Stopwatch]::StartNew()
    do {
        $rootExit = Get-FirefoxExitObservation $root
        # One process has one result even when both roles point to its handles.
        $launcherExit = if ($relation -eq 'same-process' -and $launcher.handleRetained -and $rootExit.handleRetained) { $rootExit }
            else { Get-FirefoxExitObservation $launcher }
        $left = $waitMilliseconds - $watch.ElapsedMilliseconds
        if ($left -le 0 -or !$root -or
            ($launcherExit.reason -ne 'still-running' -and $rootExit.reason -ne 'still-running')) { break }
        Start-Sleep -Milliseconds ([Math]::Min(100, $left))
    } while ($true)
    $timedOut = $waitMilliseconds -gt 0 -and
        ($launcherExit.reason -eq 'still-running' -or $rootExit.reason -eq 'still-running')
    if ($timedOut) {
        foreach ($entry in $launcherExit, $rootExit) {
            if ($entry.reason -eq 'still-running') { $entry.reason = 'timeout' }
        }
    }
    return [ordered]@{
        relationship = $relation
        waitMilliseconds = $waitMilliseconds
        elapsedMilliseconds = $watch.ElapsedMilliseconds
        timedOut = $timedOut
        launcher = $launcherExit
        hwndRoot = $rootExit
    }
}

function Save-FirefoxProcesses($path, [switch]$After) {
    $queryStart = [DateTime]::UtcNow
    $processes = @(Get-CimInstance Win32_Process -Filter "Name='firefox.exe'" -ErrorAction Stop)
    $observed = if ($After) { $queryStart } else { [DateTime]::UtcNow }
    $processes | Select-Object ProcessId,ParentProcessId,SessionId,CommandLine,ExecutablePath,
        @{Name='CreationUtc'; Expression={$_.CreationDate.ToUniversalTime().ToString('o')}},
        @{Name='ObservedUtc'; Expression={$observed.ToString('o')}} |
        Export-Csv -LiteralPath $path -NoTypeInformation -Encoding UTF8
    return $processes
}

function Save-Screen($screen, $label) {
    $bounds = $screen.Bounds
    $bitmap = New-Object Drawing.Bitmap($bounds.Width, $bounds.Height)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    try {
        $graphics.CopyFromScreen($bounds.X, $bounds.Y, 0, 0, $bitmap.Size)
        $bitmap.Save("$out\$label.png", [Drawing.Imaging.ImageFormat]::Png)
    } finally {
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

function Get-PageResult($title) {
    if ($title -match 'G01LOG ([A-Za-z0-9+/=]+)') {
        $json = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($Matches[1]))
        $result = ConvertFrom-Json $json
        if ($result.runId -cne $runId) { return }
        if ($result.status -in 'passed', 'failed') {
            Set-Content "$out\workload.json" $json -Encoding UTF8
        }
        return $result
    }
}

function Get-CaptureWindow {
    $rect = New-Object FirefoxQualificationDesktop+Rect
    if (![FirefoxQualificationDesktop]::GetWindowRect($handle, [ref]$rect)) {
        throw 'Cannot obtain Firefox window bounds'
    }
    return @($rect.Left, $rect.Top, $rect.Right, $rect.Bottom)
}

function Observe-CaptureWindow($title) {
    [uint32]$ownerPid = 0
    if (![FirefoxQualificationDesktop]::GetWindowThreadProcessId($handle, [ref]$ownerPid)) {
        throw 'Cannot obtain the HWND owner'
    }
    $owner = Get-Process -Id $ownerPid
    $browser.Refresh()
    if ($owner.Id -ne $browser.Id -or $browser.HasExited) {
        throw 'HWND no longer belongs to the measured Firefox process'
    }
    $attachedScreen = [Windows.Forms.Screen]::FromHandle($handle)
    if ($attachedScreen.DeviceName -ne $device -or !$attachedScreen.Primary) {
        throw 'Capture window is off the verified primary display'
    }
    $uiaWindow = [Windows.Automation.AutomationElement]::FromHandle($handle)
    $namedCanvas = [Windows.Automation.PropertyCondition]::new(
        [Windows.Automation.AutomationElement]::NameProperty, 'vGPU canvas capture surface')
    $elements = $uiaWindow.FindAll([Windows.Automation.TreeScope]::Descendants, $namedCanvas)
    if ($elements.Count -ne 1 -or $elements[0].Current.IsOffscreen) {
        throw 'Unique on-screen canvas accessibility bounds unavailable'
    }
    $canvas = $elements[0].Current.BoundingRectangle
    if ($canvas.IsEmpty -or $canvas.Width -le 0 -or $canvas.Height -le 0) {
        throw 'Canvas accessibility bounds are empty'
    }
    $window = @(Get-CaptureWindow)
    $bounds = $attachedScreen.Bounds
    return [ordered]@{
        utc = [DateTime]::UtcNow.ToString('o')
        hwnd = $handle.ToInt64().ToString()
        foregroundHwnd = [FirefoxQualificationDesktop]::GetForegroundWindow().ToInt64().ToString()
        ownerPid = $owner.Id
        ownerCreatedUtc = $owner.StartTime.ToUniversalTime().ToString('o')
        titleMatches = ($browser.MainWindowTitle -ceq $title -and $browser.MainWindowHandle -eq $handle)
        window = $window
        canvas = @($canvas.Left, $canvas.Top, $canvas.Right, $canvas.Bottom)
        screen = @{device=$device; x=$bounds.X; y=$bounds.Y; width=$bounds.Width; height=$bounds.Height}
    }
}

function Save-Checkpoint($label, $title, $page) {
    try {
        $pre = Observe-CaptureWindow $title
        $captureScreen = [Windows.Forms.Screen]::FromHandle($handle)
        $bounds = $captureScreen.Bounds
        if ($captureScreen.DeviceName -ne $pre.screen.device -or
            $bounds.X -ne $pre.screen.x -or $bounds.Y -ne $pre.screen.y -or
            $bounds.Width -ne $pre.screen.width -or $bounds.Height -ne $pre.screen.height) {
            throw 'Capture screen bounds changed'
        }
        $startUtc = [DateTime]::UtcNow.ToString('o')
        Save-Screen $captureScreen $label
        $endUtc = [DateTime]::UtcNow.ToString('o')
        $post = Observe-CaptureWindow $title
        [ordered]@{
            page = $page
            before = $pre
            after = $post
            captureStartUtc = $startUtc
            captureEndUtc = $endUtc
            sha256 = (Get-FileHash -LiteralPath "$out\$label.png" -Algorithm SHA256).Hash
        } | ConvertTo-Json -Depth 8 | Set-Content "$out\$label.screen.json" -Encoding UTF8
    } catch {
        $_ | Out-String | Set-Content "$out\$label.screen-error.txt" -Encoding UTF8
    }
}

$before = Save-Desktop before
$adapter = @($before -cmatch '^adapter\[0\] luid=[0-9a-f:]+ pci=10de:26b1 subsys=([0-9a-f]{8}) .* flags=0x00000000 ' |
    Select-Object -Unique)
$primaryJoin = @($before -cmatch '^primary_path=(\d+) dxgi_ordinal=0$')
if ($adapter.Count -ne 1 -or $primaryJoin.Count -ne 1) {
    throw 'OSVGPU must be the attached primary at DXGI ordinal 0'
}
$null = $adapter[0] -cmatch ' subsys=([0-9a-f]{8}) '
$subsystem = $Matches[1]
$null = $primaryJoin[0] -cmatch '^primary_path=(\d+) '
$pathIndex = $Matches[1]
if (!($before -match "^path\[$pathIndex\] source_instance=`"PCI\\VEN_10DE&DEV_26B1&SUBSYS_${subsystem}&")) {
    throw 'Primary CCD source PnP identity differs from the DXGI adapter'
}
$primary = @($before | Select-Object -Unique |
    Where-Object { $_ -cmatch '^gdi\[\d+\] name="([^"]+)" .* attached=1 primary=1 ' })
if ($primary.Count -ne 1 -or $primary[0] -cnotmatch '^gdi\[\d+\] name="([^"]+)"') {
    throw 'Could not identify the primary display'
}
$device = $Matches[1]
$runId = [Guid]::NewGuid().ToString('N')
$url = ([uri]$workload).AbsoluteUri + "?webgl=$WebGL&capture=firefox&run=$runId"
$job = $null
$browser = $null
$launcherObservation = $null
$rootObservation = $null
$observedHwnd = $null
$runFailure = $null
$runPhase = 'launch'
try {
    $launchUtc = [DateTime]::UtcNow.ToString('o')
    $arguments = "-no-remote -profile `"$browserProfile`" `"$url`""
    if ($ObserveExitSeconds) {
        $launcherObservation = Start-FirefoxObservedLauncher $fox $arguments
    } else {
        Start-Process -FilePath $fox -ArgumentList $arguments
    }
    $runPhase = 'startup'
    $escapedProfile = [regex]::Escape($browserProfile)
    $profileArgument = '(?:^|\s)-profile\s+(?:"{0}"|{0})(?:\s|$)' -f $escapedProfile
    Write-Host "Bring the workload tab to the foreground on $device and dismiss any first-run prompts."
    Write-Host 'The runner starts measured frames automatically after the counter baseline.'

    $ready = $false
    for ($i = 0; $i -lt 120; $i++) {
        # The Windows Firefox launcher can hand off to a different PID.
        $roots = @(Get-CimInstance Win32_Process -Filter "Name='firefox.exe'" | Where-Object {
            Test-FirefoxProfileRoot $_ $fox $profileArgument
        })
        $windows = @($roots | ForEach-Object {
            Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue
        } | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero })
        if ($windows.Count -ne 1) {
            Start-Sleep -Seconds 1
            continue
        }
        $candidate = $windows[0]
        if ($ObserveExitSeconds) {
            $tracked = New-FirefoxProcessObservation $candidate
            $metadata = @($roots | Where-Object { $_.ProcessId -eq $tracked.pid })
            if ($metadata.Count -ne 1 -or !(Test-FirefoxProcessLifetime $tracked $metadata[0])) {
                Start-Sleep -Seconds 1
                continue
            }
            $candidate.Refresh()
            $selectedHwnd = $candidate.MainWindowHandle
            [uint32]$selectedOwner = 0
            if ($candidate.HasExited -or $selectedHwnd -eq [IntPtr]::Zero -or
                ![FirefoxQualificationDesktop]::GetWindowThreadProcessId($selectedHwnd, [ref]$selectedOwner) -or
                $selectedOwner -ne $tracked.pid) {
                Start-Sleep -Seconds 1
                continue
            }
            $rootObservation = $tracked
        } else {
            $null = $candidate.Handle
        }
        $browser = $candidate
        if ($ObserveExitSeconds) {
            $handle = $selectedHwnd
            $observedHwnd = $handle.ToInt64().ToString()
        } else {
            $handle = $browser.MainWindowHandle
        }
        if (Get-PageResult $browser.MainWindowTitle) {
            $screen = [Windows.Forms.Screen]::FromHandle($handle)
            if ($screen.DeviceName -eq $device) { Save-Screen $screen complete }
            $null = Save-Desktop after
            throw 'Workload ended before measurement. See workload.json.'
        }
        if ($browser.MainWindowTitle -match '^vGPU ANGLE .+ ready' -and
            $handle -ne [IntPtr]::Zero -and
            $handle -eq [FirefoxQualificationDesktop]::GetForegroundWindow()) {
            $screen = [Windows.Forms.Screen]::FromHandle($handle)
            if ($screen.DeviceName -eq $device) {
                $ready = $true
                break
            }
        }
        Start-Sleep -Seconds 1
    }
    if (!$ready) { throw 'Workload did not become ready on the primary display' }
    $runPhase = 'workload'
    $root = [Windows.Automation.AutomationElement]::FromHandle($handle)
    $condition = [Windows.Automation.PropertyCondition]::new(
        [Windows.Automation.AutomationElement]::NameProperty, 'Start measured frames')
    $button = $root.FindFirst([Windows.Automation.TreeScope]::Descendants, $condition)
    if (!$button) { throw 'Workload start button unavailable' }
    $invoke = $button.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern)

    $snapshot = Save-FirefoxProcesses "$out\process-before.csv"
    $gpu = @($snapshot | Where-Object {
        $_.ParentProcessId -eq $browser.Id -and $_.ExecutablePath -eq $fox -and
        $_.CommandLine -match '(?:^|\s)-contentproc\s' -and $_.CommandLine -match '\s+gpu$'
    })
    if ($LaunchReceiptDirectory) {
        if ($gpu.Count -ne 1) { throw 'Launch receipt requires one GPU worker' }
        $rootEntry = @($snapshot | Where-Object { $_.ProcessId -eq $browser.Id })
        if ($rootEntry.Count -ne 1) { throw 'Launch receipt root is ambiguous' }
        $births = @{}
        foreach ($entry in @($rootEntry[0], $gpu[0])) {
            $process = Get-Process -Id $entry.ProcessId -ErrorAction Stop
            $birth = $process.StartTime.ToUniversalTime().ToFileTimeUtc()
            $cimBirth = $entry.CreationDate.ToUniversalTime().ToFileTimeUtc()
            if ([Math]::Abs($birth - $cimBirth) -ge 10 -or $process.SessionId -ne $entry.SessionId) {
                throw 'Process identity changed after Win32_Process snapshot'
            }
            $births[$entry.ProcessId] = $birth.ToString([Globalization.CultureInfo]::InvariantCulture)
        }
        $receiptPath = Join-Path (Get-Item -LiteralPath $LaunchReceiptDirectory).FullName 'launch-receipt.json'
        if (Test-Path -LiteralPath $receiptPath) { throw 'Launch receipt already exists' }
        [ordered]@{
            source = 'Win32_Process snapshot before workload'
            observed_utc = [DateTime]::UtcNow.ToString('o')
            root = [ordered]@{ pid = $rootEntry[0].ProcessId
                create_time = $births[$rootEntry[0].ProcessId]
                image = (Get-NtImage $rootEntry[0].ExecutablePath); session = $rootEntry[0].SessionId }
            worker = [ordered]@{ pid = $gpu[0].ProcessId
                create_time = $births[$gpu[0].ProcessId]
                image = (Get-NtImage $gpu[0].ExecutablePath); session = $gpu[0].SessionId
                parent = $gpu[0].ParentProcessId }
        } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receiptPath -Encoding UTF8
    }
    $moduleReceiptHash = $null
    $moduleReceiptStatus = 'worker-absent-or-ambiguous'
    if ($gpu.Count -eq 1) {
        $moduleReceipt = Join-Path $out 'module-receipt.json'
        try {
            & (Join-Path $PSScriptRoot '..\..\tools\capture-firefox-module-receipt.ps1') `
                -ProcessId $gpu[0].ProcessId -OutputPath $moduleReceipt
            $moduleReceiptHash = (Get-FileHash -LiteralPath $moduleReceipt -Algorithm SHA256).Hash.ToLowerInvariant()
            $moduleReceiptStatus = 'captured'
        } catch {
            $moduleReceiptStatus = 'collection-failed'
            $_.Exception.Message | Set-Content -LiteralPath (Join-Path $out 'module-receipt-error.txt') -Encoding UTF8
        }
    }
    # Collect the browser result even when the browser has no unique GPU child.
    $job = Start-Job -ArgumentList $out -ScriptBlock {
        param($directory)
        $ErrorActionPreference = 'Stop'
        $path = Join-Path $directory 'engines.csv'
        Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples 45 `
            -ErrorAction SilentlyContinue -ErrorVariable counterErrors |
            ForEach-Object {
                $_.CounterSamples | Select-Object InstanceName,Status,
                    @{Name='TimestampUtc'; Expression={$_.Timestamp.ToUniversalTime().ToString('o')}},
                    @{Name='CookedValue'; Expression={$_.CookedValue.ToString('R', [cultureinfo]::InvariantCulture)}} |
                    Export-Csv -LiteralPath $path -Append -NoTypeInformation -Encoding UTF8
                if ($_.CounterSamples.Count) {
                    $stamp = $_.Timestamp.ToUniversalTime().ToString('o')
                    if (!(Test-Path "$directory\counter-first.utc")) {
                        Set-Content "$directory\counter-first.utc" $stamp
                    }
                    Set-Content "$directory\counter-last.utc" $stamp
                }
            }
        if ($counterErrors) { $counterErrors | Out-File "$directory\counter-errors.txt" }
    }
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while (!(Test-Path "$out\counter-first.utc")) {
        if ($job.State -notin 'Running', 'NotStarted' -or [DateTime]::UtcNow -gt $deadline) {
            Receive-Job $job
            throw 'GPU Engine baseline was not captured'
        }
        Start-Sleep -Milliseconds 100
    }
    if ([FirefoxQualificationDesktop]::GetForegroundWindow() -ne $handle -or
        [Windows.Forms.Screen]::FromHandle($handle).DeviceName -ne $device) {
        throw 'Workload lost foreground or moved before measured frames'
    }
    $browser.Refresh()
    if ($browser.MainWindowTitle -notmatch '^vGPU ANGLE .+ ready') {
        throw 'Workload left its start gate before the counter baseline'
    }
    [ordered]@{
        webgl = $WebGL
        runId = $runId
        launchUtc = $launchUtc
        invokeUtc = [DateTime]::UtcNow.ToString('o')
        hwnd = $handle.ToInt64().ToString()
        ownerPid = $browser.Id
        ownerCreatedUtc = $browser.StartTime.ToUniversalTime().ToString('o')
        device = $device
        dpiAwareness = $dpiAwareness
        moduleReceiptStatus = $moduleReceiptStatus
        moduleReceiptSha256 = $moduleReceiptHash
    } | ConvertTo-Json | Set-Content "$out\capture-run.json" -Encoding UTF8
    $invoke.Invoke()
    $firstDeadline = [DateTime]::UtcNow.AddSeconds(8)
    while ([DateTime]::UtcNow -lt $firstDeadline) {
        $browser.Refresh()
        if ($browser.HasExited) { throw 'Firefox root exited during measurement' }
        $title = $browser.MainWindowTitle
        $first = Get-PageResult $title
        if ($first -and $first.status -eq 'running' -and $first.presentation) {
            Start-Sleep -Milliseconds 250
            Save-Checkpoint frame1 $title $first
            break
        }
        if ($first -and $first.status -eq 'failed') { break }
        Start-Sleep -Milliseconds 100
    }

    $page = $null
    for ($i = 0; $i -lt 60; $i++) {
        $browser.Refresh()
        if ($browser.HasExited) { throw 'Firefox root exited during measurement' }
        $title = $browser.MainWindowTitle
        $measured = Get-PageResult $title
        if ($measured -and $measured.status -in 'passed', 'failed') {
            $page = $measured
            break
        }
        Start-Sleep -Seconds 1
    }
    if (!$page) { throw 'No measured page result' }
    Start-Sleep -Milliseconds 250
    Save-Checkpoint complete $title $page
    if (!(Wait-Job $job -Timeout 55) -or $job.State -ne 'Completed') {
        throw 'GPU Engine collection did not finish'
    }
    Receive-Job $job
    $null = Save-FirefoxProcesses "$out\process-after.csv" -After
    $null = Save-Desktop after
    $runPhase = 'post-workload'

    if ($page.status -ne 'passed' -or !$page.startUtc -or !$page.endUtc -or $gpu.Count -ne 1) {
        throw 'No successful bounded workload or unique initial GPU child. See captured evidence.'
    }
    $firstSample = [DateTimeOffset](Get-Content "$out\counter-first.utc")
    $lastSample = [DateTimeOffset](Get-Content "$out\counter-last.utc")
    if ($firstSample -gt [DateTimeOffset]$page.startUtc -or $lastSample -lt [DateTimeOffset]$page.endUtc) {
        throw 'GPU Engine sample sets do not cover the measured workload'
    }
    [ordered]@{
        startUtc = $page.startUtc
        endUtc = $page.endUtc
        root = $browser.Id
        worker = $gpu[0].ProcessId
        role = 'gpu'
        executable = $fox
        profile = $browserProfile
    } | ConvertTo-Json | Set-Content "$out\join.json" -Encoding UTF8
    if (!$ObserveExitSeconds) {
        Write-Host "Capture saved to $out. Keep the browser open for the page JSON and about:support."
    }
} catch {
    $runFailure = $_
    throw
} finally {
    $finalFailure = $null
    try {
        if ($browser) {
            $browser.Refresh()
            $exited = $browser.HasExited
            $code = if ($exited) { $browser.ExitCode } else { $null }
            [ordered]@{pid=$browser.Id; exited=$exited; exitCode=$code} |
                ConvertTo-Json | Set-Content "$out\browser-process.json" -Encoding UTF8
        }
    } catch {
        $finalFailure = $_
        Write-Warning "Cannot save the legacy browser process snapshot: $_" -WarningAction Continue
    }
    try {
        if ($job) {
            if ($job.State -in 'Running', 'NotStarted') { Stop-Job $job }
            Remove-Job $job
        }
    } catch {
        if (!$finalFailure) { $finalFailure = $_ }
        Write-Warning "Cannot clean up the counter job: $_" -WarningAction Continue
    }
    try {
        if ($ObserveExitSeconds) {
            $waitMilliseconds = 0
            if ($runPhase -eq 'post-workload' -and $rootObservation) {
                Write-Host "Save the page JSON and about:support to $out, then close Firefox normally."
                Write-Host "The exit observation window is $ObserveExitSeconds seconds."
                $waitMilliseconds = $ObserveExitSeconds * 1000
            }
            $evidence = Get-FirefoxProcessExits $launcherObservation $rootObservation $waitMilliseconds
            $evidence.runId = $runId
            $evidence.launchUtc = $launchUtc
            $evidence.phase = $runPhase
            $evidence.runnerSucceeded = !$runFailure
            $evidence.hwnd = $observedHwnd
            $evidence.childExitsObserved = $false
            $evidence | ConvertTo-Json -Depth 5 | Set-Content "$out\browser-exits.json" -Encoding UTF8
        }
    } catch {
        if (!$finalFailure) { $finalFailure = $_ }
        Write-Warning "Cannot save browser exit observations: $_" -WarningAction Continue
    }
    if (!$runFailure -and $finalFailure) { throw $finalFailure }
}
