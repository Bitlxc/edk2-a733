@echo off
setlocal
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0collect-sdc1.ps1" %*
set "rc=%errorlevel%"
echo SDC1_COLLECT_EXIT=%rc%
pause
exit /b %rc%
