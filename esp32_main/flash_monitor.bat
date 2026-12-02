@echo off
setlocal
title ESP32-P4 Flash + Monitor

rem ============ CONFIG ============
set "PROJ_DIR=C:\esp32_test"
set "IDF_PATH=C:\Espressif\frameworks\esp-idf-v5.5.5"
set "IDF_PYTHON=C:\Espressif\python_env\idf5.5_py3.11_env\Scripts"
set "IDF_GIT=C:\Espressif\tools\idf-git\2.44.0\cmd"
set "PORT=COM15"
set "BAUD=460800"
rem ================================

rem --- put ESP-IDF python & git on PATH first ---
set "PATH=%IDF_PYTHON%;%IDF_GIT%;%PATH%"

cd /d "%PROJ_DIR%"

echo [1/3] Activating ESP-IDF environment...
call "%IDF_PATH%\export.bat"
if errorlevel 1 (
    echo.
    echo [ERROR] ESP-IDF activate failed. Check IDF_PATH.
    pause
    exit /b 1
)

echo.
echo [2/3] Flashing to %PORT% @ %BAUD% ...
echo        (Make sure no monitor window is holding the COM port)
echo.
idf.py -p %PORT% -b %BAUD% flash
if errorlevel 1 (
    echo.
    echo [ERROR] Flash failed. Check USB cable / COM port / power.
    pause
    exit /b 1
)

echo.
echo [3/3] Flash OK. Opening serial monitor...
echo        Exit monitor with: Ctrl + ]   (menu: Ctrl + T)
echo.
idf.py -p %PORT% monitor

echo.
echo Monitor exited.
pause
