# Read-only snapshot or offline comparison of persistent miniport callback records.
[CmdletBinding(DefaultParameterSetName='Snapshot')]
param(
    [Parameter(Mandatory, ParameterSetName='Snapshot')]
    [Parameter(Mandatory, ParameterSetName='Compare')]
    [ValidateNotNullOrEmpty()][string]$AttemptId,

    [Parameter(Mandatory, ParameterSetName='Compare')][string]$Before,
    [Parameter(Mandatory, ParameterSetName='Compare')][string]$After
)
$ErrorActionPreference = 'Stop'
$slots = 'AdapterShutdownResetTrace','AdapterPowerTransitionTrace',
    'ChildShutdownResetTrace','ChildPowerTransitionTrace','AdapterPowerD0Trace','ChildPowerD0Trace',
    'StopReleasePostDisplayTrace','StopDevice'
function Test-Integer($Value) {
    return ($Value -is [int32] -or $Value -is [int64] -or
            $Value -is [uint32] -or $Value -is [uint64])
}

function Test-Record($Slot, $Record) {
    if ($Record -isnot [PSCustomObject] -or $Record.Format -isnot [string] -or
        !(Test-Integer $Record.Time) -or
        $Record.Time -le 0 -or $Record.Time -gt [long]::MaxValue) { return $false }
    $fields = @('Status')
    if ($Slot -eq 'StopDevice') {
        if ($Record.Format -cne 'LegacyPair') { return $false }
    } else {
        if ($Record.Format -cne 'V1') { return $false }
        $fields += 'Uid', 'DevicePowerState', 'ActionType'
    }
    foreach ($name in $fields) {
        $value = $Record.$name
        if (!(Test-Integer $value) -or $value -lt 0 -or $value -gt [uint32]::MaxValue) {
            return $false
        }
    }
    return $true
}

if ($PSCmdlet.ParameterSetName -eq 'Snapshot') {
    $os = Get-CimInstance Win32_OperatingSystem
    $machineId = (Get-CimInstance Win32_ComputerSystemProduct).UUID
    if (!$os.LastBootUpTime -or !$os.CSName -or !$machineId) { throw 'Missing machine or boot identity' }
    try {
        $values = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters'
    } catch [System.Management.Automation.ItemNotFoundException] {
        $values = $null
    }
    $records = [ordered]@{}
    foreach ($slot in $slots) {
        if ($slot -eq 'StopDevice') {
            if ($null -ne $values.StopDeviceTime100nsTrace -and $null -ne $values.StopDeviceStatusTrace) {
                $records[$slot] = @{ Time=$values.StopDeviceTime100nsTrace
                    Status=$values.StopDeviceStatusTrace; Format='LegacyPair' }
            } elseif ($null -ne $values.StopDeviceTime100nsTrace -or $null -ne $values.StopDeviceStatusTrace) {
                $records[$slot] = @{ Format='Incomplete' }
            }
            continue
        }
        $blob = $values.$slot
        if ($null -eq $blob) { continue }
        if ($blob -isnot [byte[]] -or $blob.Length -ne 32 -or
            [BitConverter]::ToUInt32($blob, 8) -ne 1 -or
            [BitConverter]::ToUInt32($blob, 28) -ne 0) {
            $records[$slot] = @{ Format='Invalid' }
            continue
        }
        $records[$slot] = @{ Time=[BitConverter]::ToInt64($blob,0); Format='V1'
            Status=[BitConverter]::ToUInt32($blob,12); Uid=[BitConverter]::ToUInt32($blob,16)
            DevicePowerState=[BitConverter]::ToUInt32($blob,20); ActionType=[BitConverter]::ToUInt32($blob,24) }
    }
    [ordered]@{ Schema=1; AttemptId=$AttemptId; Machine=$os.CSName; MachineId=$machineId
        Boot=$os.LastBootUpTime.ToUniversalTime().ToFileTimeUtc()
        Capture=[datetime]::UtcNow.ToFileTimeUtc(); Records=$records } | ConvertTo-Json -Depth 5
    return
}

$pre = Get-Content -LiteralPath $Before -Raw | ConvertFrom-Json
$post = Get-Content -LiteralPath $After -Raw | ConvertFrom-Json
foreach ($snapshot in $pre, $post) {
    if (!(Test-Integer $snapshot.Schema) -or !(Test-Integer $snapshot.Boot) -or
        !(Test-Integer $snapshot.Capture) -or $snapshot.Capture -gt [long]::MaxValue -or
        $snapshot.Records -isnot [pscustomobject]) {
        throw 'Snapshots do not bracket a restart attempt for the same machine'
    }
}
if ($pre.Schema -ne 1 -or $post.Schema -ne 1 -or
    $pre.AttemptId -cne $AttemptId -or $post.AttemptId -cne $AttemptId -or
    !$pre.Machine -or $pre.Machine -ine $post.Machine -or
    !$pre.MachineId -or $pre.MachineId -ine $post.MachineId -or
    !($pre.Boot -gt 0 -and $pre.Boot -le $pre.Capture -and
      $pre.Capture -lt $post.Boot -and $post.Boot -le $post.Capture) -or
    $null -eq $pre.Records -or $null -eq $post.Records) {
    throw 'Snapshots do not bracket a restart attempt for the same machine'
}
foreach ($slot in $slots) {
    $old = $pre.Records.$slot
    $record = $post.Records.$slot
    $classification = if ($null -eq $record) { 'Missing' }
        elseif ($slot -eq 'StopDevice' -and $record.Format -ceq 'Incomplete') { 'Incomplete' }
        elseif (!(Test-Record $slot $record) -or $record.Time -gt $post.Capture) { 'Invalid' }
        elseif ($record.Time -le $pre.Capture -or ((Test-Record $slot $old) -and $record.Time -le $old.Time)) { 'Stale' }
        elseif ($record.Time -ge $post.Boot) { 'CurrentBoot' }
        else { 'PreviousBootWindow' }
    [pscustomobject]@{ AttemptId=$AttemptId; Slot=$slot; Classification=$classification; Record=$record }
}
