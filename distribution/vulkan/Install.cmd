@echo off
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Manage.ps1" -Action Install %*
set "RESULT=%ERRORLEVEL%"
pause
exit /b %RESULT%
