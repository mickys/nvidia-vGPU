# Stop the trace; give every Direct3D device of each terminal process its adapter
# and count VidSchMarkDeviceAsError by reason.
$ErrorActionPreference='SilentlyContinue'
logman.exe stop g02dxg -ets | Out-Null
$meta=@{}
foreach ($e in (Get-WinEvent -ListProvider Microsoft-Windows-DxgKrnl).Events) {
  $names = ([regex]::Matches($e.Template, 'data name="([^"]+)"') | ForEach-Object { $_.Groups[1].Value })
  if (-not $meta.ContainsKey([int]$e.Id)) { $meta[[int]$e.Id] = @($e.Task.Name, @($names)) }
}
function Field($x, $name) { $m=$meta[[int]$x.Id]; if (-not $m) { return $null }; $i=[array]::IndexOf($m[1],$name); if ($i -ge 0 -and $i -lt $x.Properties.Count) { $x.Properties[$i].Value } }
function Show($x) {
  $m=$meta[[int]$x.Id]
  $pairs = for ($j=0; $j -lt $x.Properties.Count; $j++) { $n = if ($m -and $j -lt $m[1].Count) { $m[1][$j] } else { "p$j" }; $v=$x.Properties[$j].Value; if ($v -is [byte[]]) { "$n=<$($v.Length)b>" } elseif ($v -is [string] -or $v -is [bool]) { "$n=$v" } elseif ("$v" -match '^-?\d+$' -and ([int64]$v -gt 0xffff -or [int64]$v -lt 0)) { "$n=0x$('{0:x}' -f [int64]$v)" } else { "$n=$v" } }
  "id=$($x.Id) $($m[0]) op=$($x.Opcode) pid=$($x.ProcessId) $($pairs -join ' ')"
}
$every = @(Get-WinEvent -Path C:\ProgramData\g02\dxg.etl -Oldest)
$names=@{}
Get-Process | ForEach-Object { $names[$_.Id]=$_.ProcessName }
foreach ($x in $every.Where({ $_.ProviderName -eq 'Microsoft-Windows-Kernel-Process' -and $_.Id -le 2 })) {
  $image = $x.Properties.Value | Where-Object { $_ -is [string] -and $_ -match '\.exe' } | Select-Object -First 1
  if ($image) { $names[[int]$x.Properties[0].Value] = Split-Path $image -Leaf }
}
$all = @($every.Where({ $_.ProviderName -eq 'Microsoft-Windows-DxgKrnl' }))
"events=$($all.Count) etl_bytes=$((Get-Item C:\ProgramData\g02\dxg.etl).Length)"
"driver $((Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*').DriverVersion)"
$errors = @($all.Where({ $_.Id -eq 467 }))
"VidSchMarkDeviceAsError=$($errors.Count)"
$errors | Group-Object { "reason=$($_.Properties[$_.Properties.Count-1].Value) process=$($names[[int]$_.ProcessId])" } | ForEach-Object { "  $($_.Name) n=$($_.Count)" }
'--- one error event with its field names'
if ($errors.Count) { "  " + (Show $errors[-1]) }
$devices = @($all.Where({ $meta[[int]$_.Id] -and $meta[[int]$_.Id][0] -eq 'Device' }))
'--- one device event with its field names'
if ($devices.Count) { "  " + (Show $devices[0]) }
'--- adapters (first event per adapter that names it)'
$seen=@{}
foreach ($x in $all.Where({ $meta[[int]$_.Id] -and $meta[[int]$_.Id][0] -match 'Adapter' })) {
  $key = "$(Field $x 'pDxgAdapter')"
  if ($key -and -not $seen[$key]) { $seen[$key]=1; "  " + (Show $x) }
}
'--- device creations by terminal processes: pid, device, adapter'
$terminal = @($devices.Where({ $names[[int]$_.ProcessId] -match 'WindowsTerminal' }))
$terminal | ForEach-Object { "  pid=$($_.ProcessId) id=$($_.Id) op=$($_.Opcode) device=$('{0:x}' -f [int64](Field $_ 'hDevice')) adapter=$('{0:x}' -f [int64](Field $_ 'pDxgAdapter')) client=$(Field $_ 'ClientType')" } | Select-Object -First 80
