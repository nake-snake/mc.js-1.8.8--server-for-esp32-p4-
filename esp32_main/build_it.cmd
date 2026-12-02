@echo off
set IDF_PYTHON_ENV_PATH=C:\Espressif\python_env\idf5.5_py3.11_env
set IDF_PATH=C:\Espressif\frameworks\esp-idf-v5.5.5
set IDF_TOOLS_PATH=C:\Espressif
set PATH=C:\Espressif\tools\idf-git\2.44.0\bin;C:\Espressif\python_env\idf5.5_py3.11_env\Scripts;C:\Espressif\tools\cmake\3.30.2\bin;C:\Espressif\tools\ninja\1.12.1;C:\Espressif\tools\riscv32-esp-elf\esp-14.2.0_20260121\riscv32-esp-elf\bin;C:\Espressif\tools\ccache\4.8;C:\Espressif\tools\idf-exe\1.0.3;%PATH%
cd /d C:\esp32_test
C:\Espressif\python_env\idf5.5_py3.11_env\Scripts\python.exe C:\Espressif\frameworks\esp-idf-v5.5.5\tools\idf.py build
