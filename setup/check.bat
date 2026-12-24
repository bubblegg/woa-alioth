@echo off
rem on the phone: shows whether the setup is complete, changes nothing
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0repair.ps1" -Check
pause
