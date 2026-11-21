@echo off
setlocal DisableDelayedExpansion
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
call :checkInventory "%report%\before.txt" "%~nx2" "%~3" "%~nx4" "%~5" original || goto failed

dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\select-before-dism.log" /Get-Drivers /Format:Table >"%report%\select-before.txt" 2>&1
if errorlevel 1 goto failed
call :checkInventory "%report%\select-before.txt" "%~nx2" "%~3" "%~nx4" "%~5" current || goto failed

dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\remove-dism.log" /Remove-Driver /Driver:%~nx2 >"%report%\remove.txt" 2>&1
set "result=%errorlevel%"
>"%report%\remove-exit.txt" echo %result%
if not "%result%"=="0" goto failed
dism /English /Image:%image% /ScratchDir:"%report%\scratch" /LogPath:"%report%\select-after-dism.log" /Get-Drivers /Format:Table >"%report%\select-after.txt" 2>&1
if errorlevel 1 goto failed
if exist "%~1\Windows\INF\%~nx2" goto failed
if not exist "%~1\Windows\INF\%~nx4" goto failed
call :checkInventory "%report%\select-after.txt" "%~nx2" "%~3" "%~nx4" "%~5" final || goto failed
>"%report%\select-complete.txt" echo %~nx4 %~5
type "%report%\remove.txt"
echo Verify the final offline inventory before shutting down WinPE.
exit /b 0

:failed
echo Offline selection stopped. Preserve %report% and discard the child.
exit /b 1

:checkInventory
rem Arguments: table, old OEM/version, new OEM/version, inventory phase.
if not exist "%~1" exit /b 1
set "oldSeen="
set "newSeen="
for /f "usebackq delims=" %%L in ("%~1") do (
    set "inventoryRow=%%L"
    rem The first word locates even malformed target rows. The full row is checked below.
    for /f "tokens=1 delims=|" %%Y in ("%%L") do for /f "tokens=1" %%Z in ("%%Y") do (
        if /i "%%Z"=="%~2" (
            if defined oldSeen exit /b 1
            set "oldSeen=1"
            call :checkRow "%~2" "%~3" || exit /b 1
        )
        if /i "%%Z"=="%~4" (
            if defined newSeen exit /b 1
            set "newSeen=1"
            call :checkRow "%~4" "%~5" || exit /b 1
        )
    )
)
if "%~6"=="final" (
    if defined oldSeen exit /b 1
    if not defined newSeen exit /b 1
) else (
    if not defined oldSeen exit /b 1
    if "%~6"=="original" (
        if defined newSeen exit /b 1
    ) else if not defined newSeen exit /b 1
)
exit /b 0

:checkRow
rem Prefix each field before FOR /F splits it, so an empty cell cannot shift a later field.
setlocal EnableDelayedExpansion
set "cells=_!inventoryRow:|=|_!"
for /f "tokens=1-8 delims=|" %%A in ("!cells!") do (
    setlocal DisableDelayedExpansion
    set "rowOem=%%A"
    set "rowOriginal=%%B"
    set "rowInbox=%%C"
    set "rowClass=%%D"
    set "rowProvider=%%E"
    set "rowDate=%%F"
    set "rowVersion=%%G"
    set "rowExtra=%%H"
    if not defined rowVersion exit /b 1
    if defined rowExtra exit /b 1
    setlocal EnableDelayedExpansion
    call :checkCell rowOem "%~1" || exit /b 1
    call :checkCell rowOriginal "osvgpu-wddm.inf" || exit /b 1
    call :checkCell rowVersion "%~2" || exit /b 1
    for %%J in (rowInbox rowClass rowProvider rowDate) do (
        call :checkCell %%J || exit /b 1
    )
    exit /b 0
)
exit /b 1

:checkCell
rem Pass variable names, never expanded inventory text, through CALL.
if "!%~1!"=="_" exit /b 1
set "value=!%~1:~1!"
if not defined value exit /b 1
set "nonSpace=!value: =!"
if not defined nonSpace exit /b 1
set "nonSpace=!nonSpace:	=!"
if not defined nonSpace exit /b 1
for /f "tokens=1,* eol=|" %%K in ("!value!") do (
    if "%~2"=="" exit /b 0
    setlocal DisableDelayedExpansion
    set "word=%%K"
    set "remainder=%%L"
    setlocal EnableDelayedExpansion
    if defined remainder exit /b 1
    if /i not "!word!"=="%~2" exit /b 1
    exit /b 0
)
exit /b 1
