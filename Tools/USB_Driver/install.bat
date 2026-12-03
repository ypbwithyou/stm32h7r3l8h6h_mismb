@echo off
setlocal EnableExtensions
cd /d "%~dp0"
title hunterMini USB CDC 驱动工具

set "LOG=%TEMP%\hunterMini_usb_driver.log"
echo. >> "%LOG%"
echo [%date% %time%] start, args=%~1, dir=%CD% >> "%LOG%"

rem ---- 已是提权副本，直接进入菜单 ----
if /i "%~1"=="--elevated" goto admin_ok

rem ---- 管理员权限检查(fltmc 与 fsutil 双重判断) ----
fltmc >nul 2>&1
if not errorlevel 1 goto admin_ok
fsutil dirty query %SystemDrive% >nul 2>&1
if not errorlevel 1 goto admin_ok

echo 正在申请管理员权限，请在弹出的 UAC 窗口点"是"...
echo [%date% %time%] request elevation >> "%LOG%"
powershell -NoProfile -Command "try { Start-Process -FilePath '%~f0' -ArgumentList '--elevated' -Verb RunAs -Wait -ErrorAction Stop } catch { Write-Host ('提权失败: ' + $_.Exception.Message) -ForegroundColor Red }"
echo [%date% %time%] elevation returned, rc=%errorlevel% >> "%LOG%"
echo.
echo 如未看到安装窗口，请右键本文件选择"以管理员身份运行"。
pause
exit /b

:admin_ok
echo [%date% %time%] admin ok, show menu >> "%LOG%"
:menu
cls
echo ==========================================================
echo              hunterMini USB CDC 驱动工具
echo ==========================================================
echo.
echo    [1] 安装驱动     设备管理器显示为 hunterMini
echo    [2] 卸载驱动     恢复为 "USB 串行设备"
echo    [3] 开启测试签名 首次安装前执行，需要重启
echo    [4] 修改显示名   保留当前驱动，立即生效
echo    [5] 还原显示名   恢复默认名称
echo    [0] 退出
echo.
choice /c 123450 /n /m "请输入序号: "
if errorlevel 6 exit /b
if errorlevel 5 goto restore
if errorlevel 4 goto rename
if errorlevel 3 goto testsign
if errorlevel 2 goto uninstall
if errorlevel 1 goto install
goto menu

:install
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1"
goto done

:uninstall
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -Uninstall
goto done

:testsign
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -EnableTestSigning
goto done

:rename
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -RenameOnly
goto done

:restore
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -RestoreName
goto done

:done
echo.
pause
goto menu
