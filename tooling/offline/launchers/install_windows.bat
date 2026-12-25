@echo off
chcp 65001 >nul 2>&1
setlocal
cd /d "%~dp0"

set "SCRIPT=runtime\tools\piano-install"
if not exist "%SCRIPT%" set "SCRIPT=tools\piano-install"

where py >nul 2>&1
if %ERRORLEVEL% EQU 0 (
    py -3 "%SCRIPT%" wizard --bundle "%~dp0"
    goto :done
)

where python >nul 2>&1
if %ERRORLEVEL% EQU 0 (
    python "%SCRIPT%" wizard --bundle "%~dp0"
    goto :done
)

echo [ERROR] Python 3.10+ not found. Please install Python 3 from https://www.python.org/downloads/
:done
echo.
pause
