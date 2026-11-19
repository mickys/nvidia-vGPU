param(
    [scriptblock]$Collector = [scriptblock]::Create(
        (Get-Content -Raw "$PSScriptRoot/../tools/capture-wddm-pnp.ps1"))
)

$ErrorActionPreference = 'Stop'
$mock = {
    $id = 'PCI\VEN_10DE&DEV_26B1\test'
    function Get-CimInstance { @{LastBootUpTime=[datetime]'2026-01-02T03:04:05Z'} }
    function pnputil.exe {
        if ($args[2] -cne $id) { throw 'PnPUtil received a different instance' }
        $global:LASTEXITCODE = 0
    }
    function sc.exe { $global:LASTEXITCODE = 0 }
    function Get-PnpDeviceProperty {
        param($InstanceId, $KeyName)
        if ($InstanceId -cne $id) { throw 'Property query received a different instance' }
        switch ($KeyName) {
            DEVPKEY_Device_ProblemCode { @{Data=[uint32]43} }
            DEVPKEY_Device_ProblemStatus { @{Data=[int32]-1073741823} }
            DEVPKEY_Device_DevNodeStatus { @{Data=[uint32]0x01806400} }
            DEVPKEY_Device_DriverInfPath { @{Data='oem10.inf'} }
        }
    }
    function New-TestEvent($Raw) {
        $event = [pscustomobject]@{ Raw=$Raw }
        $event | Add-Member ScriptMethod ToXml { $this.Raw }
        $event
    }
    function Get-WinEvent {
        [CmdletBinding()]
        param($ListLog, $LogName, $FilterXPath, [switch]$Oldest)
        if ($ListLog) {
            if ($script:mode -eq 'metadata') { throw [UnauthorizedAccessException]::new('metadata denied') }
            return @{IsEnabled=$true; RecordCount=7}
        }
        if (-not $Oldest -or -not $FilterXPath.Contains(">= '2026-01-02T03:04:05.0000000Z'") -or
            $FilterXPath -notmatch "<= '[^']+Z'") { throw 'Invalid query bounds' }
        if ($LogName -eq 'System') {
            if ($FilterXPath -notmatch "Provider\[@Name='Microsoft-Windows-Kernel-PnP'\]") {
                throw 'Missing System provider'
            }
            Write-Error -ErrorId NoMatchingEventsFound -Message 'No events'
            return
        }
        if ($script:mode -eq 'query') { throw [UnauthorizedAccessException]::new('query denied') }
        if ($script:mode -eq 'parse') { New-TestEvent '<broken'; return }

        $escaped = [Security.SecurityElement]::Escape($id.ToLowerInvariant())
        New-TestEvent "<Event><System><EventRecordID>71</EventRecordID></System><EventData><Data>$escaped</Data><Data>0xc0000001</Data></EventData></Event>"
        New-TestEvent "<Event><System><EventRecordID>72</EventRecordID></System><UserData><Detail><Instance>$escaped</Instance></Detail></UserData></Event>"
        New-TestEvent "<Event><System><EventRecordID>73</EventRecordID></System><EventData><Data>prefix$escaped</Data></EventData></Event>"
        New-TestEvent "<Event><System><EventRecordID>74</EventRecordID></System><EventData><Data>${escaped}0</Data></EventData></Event>"
        New-TestEvent "<Event><System><EventRecordID>75</EventRecordID><Computer>$escaped</Computer></System></Event>"
    }
}
foreach ($case in 'ok', 'metadata', 'query', 'parse') {
    $command = "& {`n$mock`n`$script:mode = '$case'`n& {`n$Collector`n} -InstanceId `$id`n}"
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($command))
    $output = (& "$PSHOME/powershell.exe" -NoProfile -NonInteractive -EncodedCommand $encoded) -join "`n"
    $expected = switch ($case) {
        ok { 'MatchingRecords=2 ScannedRecords=5'; 'MatchingRecords=0 ScannedRecords=0';
             '<EventRecordID>71'; '<EventRecordID>72'; 'ProblemCode=0x0000002B';
             'ProblemStatus=0xC0000001'; '<Data>0xc0000001</Data>' }
        metadata { 'MetadataError='; 'metadata denied' }
        query { 'QueryError='; 'query denied' }
        parse { 'ParseError='; 'PartialRecords=0 ScannedRecords=1 ParseErrors=1' }
    }
    if ($LASTEXITCODE -ne [int]($case -ne 'ok')) { throw "Wrong exit for $case" }
    foreach ($line in $expected) {
        if (-not $output.Contains($line)) { throw "Missing $line in $case" }
    }
    if ($output -match '<EventRecordID>7[345]' -or
        ($case -ne 'ok' -and $output -match 'Configuration MatchingRecords=')) {
        throw "Unexpected match in $case"
    }
}
'PnP collector tests passed'
