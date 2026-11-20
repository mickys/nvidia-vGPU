# Run in the interactive Windows console, using the normal stock Firefox policy.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Firefox,
    [Parameter(Mandatory)][string]$DesktopCollector,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet(1, 2)][int]$WebGL = 2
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
public static class FirefoxQualificationDesktop {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
}
'@
[void][FirefoxQualificationDesktop]::SetProcessDPIAware()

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
        Set-Content "$out\workload.json" $json -Encoding UTF8
        return ConvertFrom-Json $json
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
$url = ([uri]$workload).AbsoluteUri + "?webgl=$WebGL&capture=firefox"
Start-Process -FilePath $fox -ArgumentList "-no-remote -profile `"$browserProfile`" `"$url`""
$escapedProfile = [regex]::Escape($browserProfile)
$profileArgument = '(?:^|\s)-profile\s+(?:"{0}"|{0})(?:\s|$)' -f $escapedProfile
Write-Host "Bring the workload tab to the foreground on $device and dismiss any first-run prompts."
Write-Host 'The runner starts measured frames automatically after the counter baseline.'

$job = $null
try {
    $ready = $false
    for ($i = 0; $i -lt 120; $i++) {
        # The Windows Firefox launcher can hand off to a different PID.
        $roots = @(Get-CimInstance Win32_Process -Filter "Name='firefox.exe'" | Where-Object {
            $_.ExecutablePath -eq $fox -and $_.CommandLine -match $profileArgument -and
            $_.CommandLine -notmatch '(?:^|\s)-contentproc(?:\s|$)'
        })
        $windows = @($roots | ForEach-Object {
            Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue
        } | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero })
        if ($windows.Count -ne 1) {
            Start-Sleep -Seconds 1
            continue
        }
        $browser = $windows[0]
        $handle = $browser.MainWindowHandle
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
    $invoke.Invoke()
    Start-Sleep -Seconds 2
    Save-Screen $screen frame1

    $page = $null
    for ($i = 0; $i -lt 60; $i++) {
        $browser.Refresh()
        if ($browser.HasExited) { throw 'Firefox root exited during measurement' }
        $page = Get-PageResult $browser.MainWindowTitle
        if ($page) { break }
        Start-Sleep -Seconds 1
    }
    if (!$page) { throw 'No measured page result' }
    Save-Screen $screen complete
    $foregroundAtEnd = [FirefoxQualificationDesktop]::GetForegroundWindow() -eq $handle -and
        [Windows.Forms.Screen]::FromHandle($handle).DeviceName -eq $device
    if (!(Wait-Job $job -Timeout 55) -or $job.State -ne 'Completed') {
        throw 'GPU Engine collection did not finish'
    }
    Receive-Job $job
    $null = Save-FirefoxProcesses "$out\process-after.csv" -After
    $null = Save-Desktop after

    if ($page.status -ne 'passed' -or !$page.startUtc -or !$page.endUtc -or $gpu.Count -ne 1) {
        throw 'No successful bounded workload or unique initial GPU child. See captured evidence.'
    }
    $firstSample = [DateTimeOffset](Get-Content "$out\counter-first.utc")
    $lastSample = [DateTimeOffset](Get-Content "$out\counter-last.utc")
    if ($firstSample -gt [DateTimeOffset]$page.startUtc -or $lastSample -lt [DateTimeOffset]$page.endUtc) {
        throw 'GPU Engine sample sets do not cover the measured workload'
    }
    if (!$foregroundAtEnd) { throw 'The workload was off the primary display or obscured at completion' }
    [ordered]@{
        startUtc = $page.startUtc
        endUtc = $page.endUtc
        root = $browser.Id
        worker = $gpu[0].ProcessId
        role = 'gpu'
        executable = $fox
        profile = $browserProfile
    } | ConvertTo-Json | Set-Content "$out\join.json" -Encoding UTF8
    Write-Host "Capture saved to $out. Keep the browser open for the page JSON and about:support."
} finally {
    if ($job) {
        if ($job.State -in 'Running', 'NotStarted') { Stop-Job $job }
        Remove-Job $job
    }
}
