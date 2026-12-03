@echo off
setlocal EnableExtensions
cd /d "%~dp0"
title 修改串口显示名为 hunterMini

rem ---- 已是提权副本，直接执行 ----
if /i "%~1"=="--elevated" goto run

fltmc >nul 2>&1
if not errorlevel 1 goto run
fsutil dirty query %SystemDrive% >nul 2>&1
if not errorlevel 1 goto run

echo 正在申请管理员权限，请在弹出的 UAC 窗口点"是"...
powershell -NoProfile -Command "try { Start-Process -FilePath '%~f0' -ArgumentList '--elevated' -Verb RunAs -Wait -ErrorAction Stop } catch { Write-Host ('提权失败: ' + $_.Exception.Message) -ForegroundColor Red }"
echo.
echo 如未看到结果，请右键本文件选择"以管理员身份运行"。
pause >nul
exit /b

:run
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -RenameOnly
echo.
echo 修改完成。若设备管理器未刷新，拔插一次 USB 或按 F5。
pause >nul
exit /b
