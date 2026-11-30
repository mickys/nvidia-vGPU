# Open a console window in the signed-in session and let it close, five times.
$ErrorActionPreference='Stop'
for($n=1;$n -le 5;$n++){
  $a=New-ScheduledTaskAction -Execute cmd.exe -Argument '/c ping -n 7 127.0.0.1 >nul'
  $p=New-ScheduledTaskPrincipal -UserId 'micky' -LogonType Interactive -RunLevel Limited
  Register-ScheduledTask -TaskName g02console -Action $a -Principal $p -Force | Out-Null
  Start-ScheduledTask g02console
  Start-Sleep 4
  "launch $n hosts: $((Get-Process WindowsTerminal,OpenConsole,conhost -ErrorAction SilentlyContinue | Where-Object SessionId -ne 0 | ForEach-Object { "$($_.ProcessName)($($_.Id))" }) -join ' ')"
  for($i=0;$i -lt 30;$i++){ Start-Sleep 1; if((Get-ScheduledTask g02console).State -eq 'Ready'){break} }
  Start-Sleep 10
  "launch $n closed, terminal still running: $([bool](Get-Process WindowsTerminal -ErrorAction SilentlyContinue))"
}
Unregister-ScheduledTask g02console -Confirm:$false
Get-PnpDevice -PresentOnly -Class Display | ForEach-Object { "display $($_.FriendlyName): $($_.Status)" }
