@echo off
setlocal
rem Run under Microsoft WinPE with only the disposable Windows disk writable.
if /i not "%SystemDrive%"=="X:" exit /b 2
reg query HKLM\SYSTEM\CurrentControlSet\Control\MiniNT >nul 2>&1 || exit /b 2
if "%~1"=="" exit /b 2
if "%~2"=="" exit /b 2
if /i "%~1"=="X:" exit /b 2
if /i "%~1"=="%~d0" exit /b 2
set "image=%~1\"
set "inf=%~dp0wddm\osvgpu-wddm.inf"
set "report=%~1\OSVGPU-Offline"
if not exist "%inf%" exit /b 2
if not exist "%~1\Windows\System32\Config\SYSTEM" exit /b 2
if not exist "%~1\Windows\INF\%~nx2" exit /b 2
if exist "%report%" exit /b 2
mkdir "%report%" || exit /b 2
mkdir "%report%\scratch" || exit /b 2

dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\before-dism.log" /Get-Drivers /Format:Table >"%report%\before.txt" 2>&1
if errorlevel 1 goto failed
set "baselineFound="
rem Split at column separators first. The remainder check rejects multiword INF cells.
for /f "usebackq tokens=1,2 delims=|" %%A in ("%report%\before.txt") do (
    for /f "tokens=1,*" %%C in ("%%A") do for /f "tokens=1,*" %%E in ("%%B") do (
        if "%%D"=="" if "%%F"=="" if /i "%%C"=="%~nx2" if /i "%%E"=="osvgpu-wddm.inf" set "baselineFound=1"
    )
)
if not defined baselineFound goto failed
dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\add-dism.log" /Add-Driver /Driver:"%inf%" >"%report%\add.txt" 2>&1
set "result=%errorlevel%"
>"%report%\add-exit.txt" echo %result%
if not "%result%"=="0" goto failed
dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\after-dism.log" /Get-Drivers /Format:Table >"%report%\after.txt" 2>&1
if errorlevel 1 goto failed
type "%report%\add.txt"
for /f "usebackq tokens=1,2 delims=|" %%A in ("%report%\after.txt") do (
    for /f "tokens=1,*" %%C in ("%%A") do for /f "tokens=1,*" %%E in ("%%B") do (
        if "%%D"=="" if "%%F"=="" if /i "%%E"=="osvgpu-wddm.inf" echo %%C %%E
    )
)
echo DISM staging finished. Verify both package entries before shutting down WinPE.
exit /b 0

:failed
echo Offline servicing stopped. Preserve %report% and discard the child.
exit /b 1
