@echo off
chcp 65001 >nul
cd /d "%~dp0"
title MC Server Cross-Net
echo.
echo   ESP32-P4 Minecraft cross-net launcher
echo   Keep this window OPEN so friends can connect.
echo.
"C:\Espressif\python_env\idf5.5_py3.11_env\Scripts\python.exe" "%~dp0start_crossnet.py"
echo.
echo   Stopped. Press any key to close...
pause >nul
