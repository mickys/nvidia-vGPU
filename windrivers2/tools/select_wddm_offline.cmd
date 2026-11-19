@echo off
setlocal
rem Run after stage_wddm_offline.cmd in the same isolated WinPE session.
rem Arguments: target volume, old published INF/version, new published INF/version.
if /i not "%SystemDrive%"=="X:" exit /b 2
reg query HKLM\SYSTEM\CurrentControlSet\Control\MiniNT >nul 2>&1 || exit /b 2
if "%~5"=="" exit /b 2
if /i "%~1"=="X:" exit /b 2
if /i "%~1"=="%~d0" exit /b 2
if /i "%~nx2"=="%~nx4" exit /b 2
if "%~3"=="%~5" exit /b 2
set "image=%~1\"
set "report=%~1\OSVGPU-Offline"
if not exist "%~1\Windows\System32\Config\SYSTEM" exit /b 2
if not exist "%~1\Windows\INF\%~nx2" exit /b 2
if not exist "%~1\Windows\INF\%~nx4" exit /b 2
if not exist "%report%\scratch\" exit /b 2
if exist "%report%\remove-exit.txt" exit /b 2
set /p result=<"%report%\add-exit.txt"
if not "%result%"=="0" exit /b 2
if not exist "%report%\before.txt" goto failed
for /f "usebackq tokens=1 delims=| " %%A in ("%report%\before.txt") do (
    if /i "%%A"=="%~nx4" goto failed
)

dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\select-before-dism.log" /Get-Drivers /Format:Table >"%report%\select-before.txt" 2>&1
if errorlevel 1 goto failed
set "oldFound="
set "newFound="
for /f "usebackq tokens=1,2,7 delims=|" %%A in ("%report%\select-before.txt") do (
    for /f %%D in ("%%A") do for /f %%E in ("%%B") do for /f %%F in ("%%C") do (
        if /i "%%E"=="osvgpu-wddm.inf" (
            if /i "%%D"=="%~nx2" if "%%F"=="%~3" set "oldFound=1"
            if /i "%%D"=="%~nx4" if "%%F"=="%~5" set "newFound=1"
        )
    )
)
if not defined oldFound goto failed
if not defined newFound goto failed

dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\remove-dism.log" /Remove-Driver /Driver:%~nx2 >"%report%\remove.txt" 2>&1
set "result=%errorlevel%"
>"%report%\remove-exit.txt" echo %result%
if not "%result%"=="0" goto failed
dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\select-after-dism.log" /Get-Drivers /Format:Table >"%report%\select-after.txt" 2>&1
if errorlevel 1 goto failed
if exist "%~1\Windows\INF\%~nx2" goto failed
if not exist "%~1\Windows\INF\%~nx4" goto failed
>"%report%\select-complete.txt" echo %~nx4 %~5
type "%report%\remove.txt"
echo Verify the final offline inventory before shutting down WinPE.
exit /b 0

:failed
echo Offline selection stopped. Preserve %report% and discard the child.
exit /b 1
