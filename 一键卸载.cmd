@echo off
chcp 65001 >nul
setlocal
title Steam-NonSteam-Notify - 一键卸载

where pwsh >nul 2>nul
if %errorlevel%==0 (
    pwsh -NoProfile -ExecutionPolicy Bypass -File "%~dp0uninstall.ps1" %*
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0uninstall.ps1" %*
)

echo.
pause
