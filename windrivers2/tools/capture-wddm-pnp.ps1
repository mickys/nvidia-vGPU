# Run in an elevated Windows PowerShell session. This script only reads guest state.
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateNotNullOrEmpty()]
    [string]$InstanceId,

    [DateTimeOffset]$StartUtc
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
if ($null -eq $boot) { throw 'Windows did not return LastBootUpTime' }
$boot = $boot.ToUniversalTime()
$now = [datetime]::UtcNow
$start = $boot
if ($PSBoundParameters.ContainsKey('StartUtc')) { $start = $StartUtc.UtcDateTime }
if ($start -gt $now) { throw 'Event query start is later than capture time' }

"Instance=$InstanceId"
"BootUtc=$($boot.ToString('o'))"
"StartUtc=$($start.ToString('o'))"
"CaptureUtc=$($now.ToString('o'))"
$failed = $false

& pnputil.exe /enum-devices /instanceid $InstanceId /drivers /services /properties
"PnpUtilExit=$LASTEXITCODE"
if ($LASTEXITCODE -ne 0) { $failed = $true }

foreach ($key in 'ProblemCode', 'ProblemStatus', 'DevNodeStatus', 'DriverInfPath') {
    try {
        $data = (Get-PnpDeviceProperty -InstanceId $InstanceId -KeyName "DEVPKEY_Device_$key").Data
        if ($null -eq $data -and $key -eq 'ProblemStatus') {
            'ProblemStatus=unavailable'
        } elseif ($key -eq 'DriverInfPath' -and $data -is [string] -and $data) {
            "DriverInfPath=$data"
        } elseif ($key -ne 'DriverInfPath' -and ($data -is [int32] -or $data -is [uint32])) {
            '{0}=0x{1:X8}' -f $key, $data
        } else {
            throw 'Missing or unexpected property data'
        }
    } catch {
        "$key QueryError=$($_.FullyQualifiedErrorId) $($_.Exception.Message)"
        $failed = $true
    }
}

foreach ($action in 'qc', 'query') {
    & sc.exe $action osvgpu-wddm
    "ScExit[$action]=$LASTEXITCODE"
    if ($LASTEXITCODE -ne 0) { $failed = $true }
}

foreach ($channel in 'Microsoft-Windows-Kernel-PnP/Configuration', 'System') {
    $provider = if ($channel -eq 'System') { "Provider[@Name='Microsoft-Windows-Kernel-PnP'] and " } else { '' }
    # Explicit UTC in XPath avoids Windows PowerShell reinterpreting UTC
    # FilterHashtable DateTime bounds as local time.
    $xpath = "*[System[${provider}TimeCreated[@SystemTime >= '$($start.ToString('o'))' and @SystemTime <= '$($now.ToString('o'))']]]"
    try {
        $metadata = Get-WinEvent -ListLog $channel
        "Channel=$channel Enabled=$($metadata.IsEnabled) RecordCount=$($metadata.RecordCount)"
    } catch {
        "Channel=$channel MetadataError=$($_.FullyQualifiedErrorId) $($_.Exception.Message)"
        $failed = $true
        continue
    }

    $scanned = 0
    $matched = 0
    $parseErrors = 0
    try {
        Get-WinEvent -LogName $channel -FilterXPath $xpath -Oldest | ForEach-Object {
            $scanned++
            try {
                $raw = $_.ToXml()
                $xml = [xml]$raw
                if ($xml.DocumentElement.LocalName -ne 'Event') {
                    throw 'Expected an Event XML root'
                }
                $fields = $xml.SelectNodes("/*[local-name()='Event']/*[local-name()='EventData']/*[local-name()='Data'][not(*)] | /*[local-name()='Event']/*[local-name()='UserData']//*[not(*)]")
                if ($fields | Where-Object { $_.InnerText -ieq $InstanceId }) {
                    $matched++
                    $raw
                }
            } catch {
                "Channel=$channel ParseError=$($_.FullyQualifiedErrorId) $($_.Exception.Message)"
                $parseErrors++
            }
        }
    } catch {
        if ($scanned -ne 0 -or $_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound,*') {
            "Channel=$channel QueryError=$($_.FullyQualifiedErrorId) $($_.Exception.Message)"
            $failed = $true
            continue
        }
    }

    if ($parseErrors) {
        "Channel=$channel PartialRecords=$matched ScannedRecords=$scanned ParseErrors=$parseErrors"
        $failed = $true
    } else {
        "Channel=$channel MatchingRecords=$matched ScannedRecords=$scanned"
    }
}
exit ([int]$failed)
