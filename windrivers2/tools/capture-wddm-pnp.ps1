# Run in an elevated Windows PowerShell session. This script only reads guest state.
# Package verification checks the named staged package. -RequireRegisteredWgl
# additionally checks the exact device's configured ICD against that package.
# Extension selection and the loaded ICD module require separate evidence.
[CmdletBinding(DefaultParameterSetName='Diagnostic')]
param(
    [Parameter(Mandatory)]
    [ValidateNotNullOrEmpty()]
    [string]$InstanceId,

    [DateTimeOffset]$StartUtc,

    # Include same-boot registration failure candidates and exact-instance removal.
    [switch]$IncludeAdapterRegistration,

    # Use the OEM name from this operation or the recorded prior binding.
    [Parameter(Mandatory, ParameterSetName='Package')]
    [ValidatePattern('^oem[0-9]+\.inf\z')]
    [string]$PublishedInf,

    # Directory containing the INF and payload from independently verified media.
    [Parameter(Mandatory, ParameterSetName='Package')]
    [string]$VerifiedPackageDirectory,

    [Parameter(Mandatory, ParameterSetName='Package')]
    [ValidateSet('wddm', 'wgl')]
    [string]$Package,

    [Parameter(ParameterSetName='Package')]
    [switch]$RequireBoundBase,

    # Require the exact display instance to register this verified WGL ICD.
    [Parameter(ParameterSetName='Package')]
    [switch]$RequireRegisteredWgl,

    # Add same-handle NT path and SHA-256 receipts for the WDDM Firefox DLLs.
    [Parameter(ParameterSetName='Package')]
    [switch]$IncludeStoreNtPaths
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

function Get-OpenFileNtReceipt([string]$Path) {
    if (-not ('StoreNtPath' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using Microsoft.Win32.SafeHandles;
public static class StoreNtPath {
    private const uint VOLUME_NAME_NT = 2;
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint GetFinalPathNameByHandleW(SafeFileHandle handle, StringBuilder path, uint length, uint flags);
    public static string[] Read(string path) {
        using (var file = new FileStream(path, FileMode.Open, FileAccess.Read,
                                         FileShare.ReadWrite | FileShare.Delete)) {
            var buffer = new StringBuilder(32768);
            uint length = GetFinalPathNameByHandleW(file.SafeFileHandle, buffer, (uint)buffer.Capacity, VOLUME_NAME_NT);
            if (length == 0) throw new Win32Exception(Marshal.GetLastWin32Error());
            if (length >= buffer.Capacity) throw new IOException("NT path exceeds receipt buffer");
            using (var sha = SHA256.Create()) {
                return new [] { buffer.ToString(), BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "") };
            }
        }
    }
}
'@
    }
    [StoreNtPath]::Read($Path)
}

function Confirm-RegisteredWgl([string]$ExpectedIcd) {
    $properties = @(Get-PnpDeviceProperty -InstanceId $InstanceId -KeyName DEVPKEY_Device_Driver)
    if ($properties.Count -ne 1 -or $properties[0].Data -isnot [string] -or
        $properties[0].Data -notmatch '^\{4d36e968-e325-11ce-bfc1-08002be10318\}\\[0-9]{4}\z') {
        throw "Expected one display class driver key for $InstanceId"
    }
    $driverKey = $properties[0].Data
    $registryPath = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$driverKey"
    $registration = Get-Item -LiteralPath $registryPath
    if ($registration.GetValueKind('OpenGLDriverName') -ne [Microsoft.Win32.RegistryValueKind]::String) {
        throw "Expected OpenGLDriverName REG_SZ at $registryPath"
    }
    $icd = $registration.GetValue('OpenGLDriverName', $null,
        [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
    if ($icd -isnot [string] -or ![string]::Equals($icd, $ExpectedIcd, [StringComparison]::OrdinalIgnoreCase)) {
        throw "OpenGLDriverName does not match the verified $PublishedInf ICD at $ExpectedIcd"
    }
    "RegisteredWglDriverKey=$driverKey"
    "RegisteredWglPath=$icd"
}

function Confirm-StorePackage {
    $infName = "osvgpu-$Package.inf"
    $catName = "osvgpu-$Package.cat"
    $class = if ($Package -eq 'wddm') { 'Display' } else { 'Extension' }
    $rows = @(Get-WindowsDriver -Online | Where-Object Driver -eq $PublishedInf)
    if ($rows.Count -ne 1 -or $rows[0].ClassName -ne $class) {
        throw "Expected one $class Driver Store row for $PublishedInf"
    }
    $storeInf = $rows[0].OriginalFileName
    $storeRoot = [IO.Path]::Combine($env:SystemRoot, 'System32', 'DriverStore', 'FileRepository')
    $storeDirectory = Split-Path -Parent $storeInf
    if ((Split-Path -Leaf $storeInf) -ne $infName -or
        (Split-Path -Parent $storeDirectory) -ne $storeRoot -or
        (Split-Path -Leaf $storeDirectory) -notmatch ('^' + [regex]::Escape($infName) + '_amd64_[0-9a-f]+\z')) {
        throw "Unexpected repository INF for ${PublishedInf}: $storeInf"
    }

    $mediaInf = Join-Path $VerifiedPackageDirectory $infName
    $inf = Get-Content -LiteralPath $mediaInf -Raw
    if ($inf -notmatch "(?im)^CatalogFile\.NTamd64\s*=\s*$([regex]::Escape($catName))[ \t]*\r?$") {
        throw "Missing expected catalog declaration in $mediaInf"
    }
    $sourceFiles = [regex]::Match($inf, '(?im)^\[SourceDisksFiles\][ \t]*\r?\n([^\[]*)')
    $payload = @(foreach ($line in ($sourceFiles.Groups[1].Value -split '\r?\n')) {
        $entry = ($line -split ';', 2)[0].Trim()
        if (!$entry) { continue }
        if ($entry -notmatch '^([a-z0-9_.-]+)\s*=\s*1$' -or $Matches[1] -in '.', '..') {
            throw "Unsupported SourceDisksFiles entry in ${mediaInf}: $entry"
        }
        $Matches[1]
    })
    if (!$payload.Count -or $inf -match '(?im)^\[SourceDisksFiles\.') {
        throw "Expected a single flat payload list in $mediaInf"
    }
    $icdName = 'osvgpu-gl-icd.dll'
    if ($RequireRegisteredWgl -and $icdName -notin $payload) {
        throw "Missing expected ICD payload in $mediaInf"
    }
    $firefoxDlls = @('osvgpu-wddm-umd.dll', 'osvgpu-shader-compiler.dll')
    if ($IncludeStoreNtPaths -and ($Package -ne 'wddm' -or
        @($firefoxDlls | Where-Object { $_ -notin $payload }).Count)) {
        throw '-IncludeStoreNtPaths requires both Firefox DLLs in the WDDM package'
    }
    foreach ($name in (@($infName, $catName) + $payload)) {
        $expected = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $VerifiedPackageDirectory $name)).Hash
        if ($IncludeStoreNtPaths -and $name -in $firefoxDlls) {
            $receipt = Get-OpenFileNtReceipt (Join-Path $storeDirectory $name)
            $actual = $receipt[1]
            "StoreNtPathFile=$name NtPath=$($receipt[0]) SHA256=$actual"
        } else {
            $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $storeDirectory $name)).Hash
        }
        "PackageFile=$name SHA256=$actual ExpectedSHA256=$expected"
        if ($actual -ne $expected) { throw "Hash mismatch for $PublishedInf $name" }
    }
    "RepositoryInf=$storeInf"
    if ($RequireRegisteredWgl) {
        Confirm-RegisteredWgl (Join-Path $storeDirectory $icdName)
    }
}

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
$boundInf = $null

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
            $boundInf = $data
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

if ($PSCmdlet.ParameterSetName -eq 'Package') {
    try {
        if ($RequireRegisteredWgl -and ($Package -ne 'wgl' -or $RequireBoundBase)) {
            throw '-RequireRegisteredWgl requires -Package wgl without -RequireBoundBase'
        }
        if ($RequireBoundBase -and ($Package -ne 'wddm' -or $boundInf -ne $PublishedInf)) {
            throw "Expected the device to bind the base $PublishedInf, found $boundInf"
        }
        Confirm-StorePackage
    } catch {
        "PackageQueryError=$($_.FullyQualifiedErrorId) $($_.Exception.Message)"
        $failed = $true
    }
}

foreach ($action in 'qc', 'query') {
    & sc.exe $action osvgpu-wddm
    "ScExit[$action]=$LASTEXITCODE"
    if ($LASTEXITCODE -ne 0) { $failed = $true }
}

$channels = @('Microsoft-Windows-Kernel-PnP/Configuration', 'System')
if ($IncludeAdapterRegistration) {
    $channels += 'Microsoft-Windows-Kernel-PnP/Device Management', 'Microsoft-Windows-DxgKrnl-Admin'
    "AdapterRegistrationBootStartUtc=$($boot.ToString('o'))"
    'DxgKrnlAdmin457And549=UnattributedCandidates'
}

foreach ($channel in $channels) {
    $provider = if ($channel -eq 'System') { "Provider[@Name='Microsoft-Windows-Kernel-PnP'] and " } else { '' }
    $eventStart = $start
    $dxgAdmin = $channel -eq 'Microsoft-Windows-DxgKrnl-Admin'
    $pnpManagement = $channel -eq 'Microsoft-Windows-Kernel-PnP/Device Management'
    if ($dxgAdmin) {
        $provider = "Provider[@Name='Microsoft-Windows-DxgKrnl'] and (EventID=457 or EventID=549) and "
        $eventStart = $boot
    } elseif ($pnpManagement) {
        $provider = "Provider[@Name='Microsoft-Windows-Kernel-PnP'] and EventID=1011 and "
        $eventStart = $boot
    }
    # Explicit UTC in XPath avoids Windows PowerShell reinterpreting UTC
    # FilterHashtable DateTime bounds as local time.
    $xpath = "*[System[${provider}TimeCreated[@SystemTime >= '$($eventStart.ToString('o'))' and @SystemTime <= '$($now.ToString('o'))']]]"
    try {
        $metadata = Get-WinEvent -ListLog $channel
        "Channel=$channel Enabled=$($metadata.IsEnabled) RecordCount=$($metadata.RecordCount)"
        if (($dxgAdmin -or $pnpManagement) -and $metadata.IsEnabled -eq $false) {
            "Channel=$channel EvidenceError=ChannelDisabled"
            $failed = $true
        }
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
                $fields = @()
                if ($pnpManagement) {
                    $fields = $xml.SelectNodes("/*[local-name()='Event']/*[local-name()='EventData']/*[local-name()='Data'][@Name='DeviceInstanceId' and not(*)]")
                } elseif (!$dxgAdmin) {
                    $fields = $xml.SelectNodes("/*[local-name()='Event']/*[local-name()='EventData']/*[local-name()='Data'][not(*)] | /*[local-name()='Event']/*[local-name()='UserData']//*[not(*)]")
                }
                if ($dxgAdmin -or ($fields | Where-Object { $_.InnerText -ieq $InstanceId })) {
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
        $countLabel = if ($dxgAdmin) { 'CandidateRecords' } else { 'MatchingRecords' }
        "Channel=$channel $countLabel=$matched ScannedRecords=$scanned"
    }
}
if (!$failed -and $PSCmdlet.ParameterSetName -eq 'Package') {
    "PackageVerified=$PublishedInf Package=$Package BoundBaseChecked=$RequireBoundBase"
    if ($RequireRegisteredWgl) { "RegisteredWglVerified=$PublishedInf" }
}
exit ([int]$failed)
