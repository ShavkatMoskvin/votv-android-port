@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_android.ps1" %*
set "result=%errorlevel%"
if not "%result%"=="0" echo Installation failed. Read the message above and retry.
pause
exit /b %result%
