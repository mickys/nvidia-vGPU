$ErrorActionPreference='Continue'
New-Item -ItemType Directory -Force C:\ProgramData\g02 | Out-Null
logman.exe stop g02dxg -ets 2>&1 | Out-Null
Remove-Item C:\ProgramData\g02\dxg.etl -Force -ErrorAction SilentlyContinue
logman.exe start g02dxg -ets -o C:\ProgramData\g02\dxg.etl -p '{802ec45a-1e99-4b83-9920-87c98277ba9d}' 0xffffffffffffffff 4 -bs 1024 -nb 64 256 -max 512 | Select-Object -Last 1
logman.exe update trace g02dxg -ets -p 'Microsoft-Windows-Kernel-Process' 0x10 4 | Select-Object -Last 1
