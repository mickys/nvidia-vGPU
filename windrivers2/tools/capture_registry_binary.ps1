param(
    [Parameter(Mandatory=$true)][string]$Key,
    [Parameter(Mandatory=$true)][string]$OutputDirectory,
    [Parameter(Mandatory=$true)][string[]]$Names
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$export = Join-Path $OutputDirectory 'raw.reg'
$binary = Join-Path $OutputDirectory 'binary.json'
& reg.exe export $Key $export /y | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'reg export failed' }
$item = Get-ItemProperty -LiteralPath ('Registry::' + $Key)
$values = [ordered]@{}
foreach ($name in $Names) {
    $value = $item.$name
    if ($value -isnot [byte[]]) { throw "Not REG_BINARY: $name" }
    $values[$name] = ([BitConverter]::ToString($value) -replace '-', '').ToLowerInvariant()
}
$values | ConvertTo-Json | Set-Content -LiteralPath $binary -Encoding utf8
