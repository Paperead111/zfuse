@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"

set GCC=gcc
where gcc >nul 2>nul || (
    if exist "C:\mingw64\bin\gcc.exe" set GCC=C:\mingw64\bin\gcc.exe
)

echo [1/5] 编译 zfuse-core
"%GCC%" -O3 -msse4.2 -mtune=generic -o zfuse-core.exe src\zfuse-core.c || goto :fail

echo [2/5] 编译 zfuse-pack
"%GCC%" -O3 -msse4.2 -mtune=generic -o zfuse-pack.exe src\zfuse-pack.c || goto :fail

echo [3/5] 编译 lcmx
"%GCC%" -O3 -msse4.2 -mtune=generic -o lcmx.exe src\lcmx.c || goto :fail

echo [4/5] 编译 lcmxn_v3
"%GCC%" -O3 -msse4.2 -mtune=generic -o lcmxn_v3.exe src\lcmxn.c || goto :fail

echo [5/5] 打包界面
python -m PyInstaller --noconfirm --onefile --windowed --name zfuse gui\zfuse_gui.py || goto :fail

echo.
echo 整理输出目录
if not exist "dist\引擎" mkdir "dist\引擎"
copy /y zfuse-pack.exe  "dist\"            >nul
copy /y zfuse-core.exe  "dist\引擎\"        >nul
copy /y lcmx.exe        "dist\引擎\"        >nul
copy /y lcmxn_v3.exe    "dist\引擎\"        >nul
copy /y zfuse-core.exe  "dist\引擎\zfuse-mid.exe" >nul
if exist docs\benchmark.html copy /y docs\benchmark.html "dist\" >nul

echo.
echo 完成，产物在 dist\
exit /b 0

:fail
echo.
echo 构建失败
exit /b 1
