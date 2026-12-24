@echo off
rem on the phone: does the setup steps that were skipped, restart afterwards
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0repair.ps1"
pause
