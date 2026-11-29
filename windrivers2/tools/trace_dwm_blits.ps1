# SPDX-License-Identifier: MIT
# Records DxgKrnl ETW while a load runs in the desktop session, and prints every blit that dwm.exe
# submitted: event 166 (source and destination rectangles, subrectangle count) and event 167 (the
# rectangles themselves), followed by a tally. Run elevated, for example as SYSTEM through the guest
# agent.
#
#   trace_dwm_blits.ps1 -OutDir W:\run\blits1 -Command 'W:\run\load.cmd' [-User micky] [-TimeoutSeconds 90]
param(
    [Parameter(Mandatory)][string]$OutDir,
    [Parameter(Mandatory)][string]$Command,
    [string]$User = 'micky',
    [int]$TimeoutSeconds = 90
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
if (Test-Path $OutDir) { throw "OutDir exists: $OutDir" }
New-Item -ItemType Directory $OutDir | Out-Null
& icacls $OutDir /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null
$dwm = @(Get-Process dwm | ForEach-Object Id)
"dwm=$($dwm -join ',')"

# cmd /c strips the outermost quotes when there are more than two, so add a pair for it to strip.
$argument = '/c ""{0}" > "{1}\load.log" 2>&1"' -f $Command, $OutDir
$task = 'osvgpu-blit-trace-' + [guid]::NewGuid().ToString('N')
Register-ScheduledTask -TaskName $task -Action (New-ScheduledTaskAction -Execute 'cmd.exe' -Argument $argument) `
    -Principal (New-ScheduledTaskPrincipal -UserId $User -LogonType Interactive -RunLevel Limited) | Out-Null
$session = 'osvgpublits'
& logman.exe start $session -p '{802ec45a-1e99-4b83-9920-87c98277ba9d}' 0xffffffffffffffff 5 -bs 256 -nb 64 256 -o "$OutDir\dxgkrnl.etl" -ets | Out-Null
if ($LASTEXITCODE -ne 0) { throw "logman start $LASTEXITCODE" }
try {
    Start-ScheduledTask -TaskName $task
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do { Start-Sleep 1 } while ((Get-ScheduledTask -TaskName $task).State -eq 'Running' -and (Get-Date) -lt $deadline)
    "LoadStillRunning=$((Get-ScheduledTask -TaskName $task).State -eq 'Running')"
} finally {
    & logman.exe stop $session -ets | Out-Null
    Unregister-ScheduledTask -TaskName $task -Confirm:$false
}
'--- load'
Get-Content "$OutDir\load.log"

$events = @(Get-WinEvent -Path "$OutDir\dxgkrnl.etl" -Oldest | Where-Object {
    $_.ProviderName -eq 'Microsoft-Windows-DxgKrnl' -and ($_.Id -eq 166 -or $_.Id -eq 167) -and $_.ProcessId -in $dwm })
"--- dwm blit events=$($events.Count)"
$lines = foreach ($event in $events) {
    $xml = [xml]$event.ToXml()
    $field = @{}
    foreach ($data in $xml.Event.EventData.Data) {
        if ($field.ContainsKey($data.Name)) { $field[$data.Name] += " $($data.'#text')" }
        else { $field[$data.Name] = [string]$data.'#text' }
    }
    if ($event.Id -eq 166) {
        "166 submit=$($field.bSubmit) redirected=$($field.bRedirectedPresent) flags=$($field.Flags) " +
        "src=$($field.'Source.Left'),$($field.'Source.Top'),$($field.'Source.Right'),$($field.'Source.Bottom') " +
        "dst=$($field.'Dest.Left'),$($field.'Dest.Top'),$($field.'Dest.Right'),$($field.'Dest.Bottom') " +
        "subrects=$($field.SubRectCount)"
    } else {
        "167 final=$($field.FinalEvent) count=$($field.RectCount) left=$($field.Left) top=$($field.Top) " +
        "right=$($field.Right) bottom=$($field.Bottom)"
    }
}
$lines
'--- tally'
$lines | Group-Object | Sort-Object Count -Descending | ForEach-Object { '{0} x {1}' -f $_.Count, $_.Name }
