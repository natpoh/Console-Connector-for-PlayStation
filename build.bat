@echo off
rem Builds the bridge into build\ and lays it out with its licences in dist\.
rem   build.bat         the bridge
rem   build.bat checks  the bridge, the checks and the bridge that never leaves this PC
setlocal
rem (a stray quote in PATH breaks vcvars)
set PATH=%PATH:"=%
cd /d "%~dp0"

set PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%
for /f "usebackq delims=" %%i in (`vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VS=%%i
if not defined VS (echo Visual Studio with C++ was not found. & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set VCPKG=%VS%\VC\vcpkg
set VCPKG_ROOT=%VCPKG%
if not exist "%VCPKG%\vcpkg.exe" (echo vcpkg was not found in Visual Studio: add it in its installer. & exit /b 1)

rem OpenSSL and Opus are built from source here, once (about a minute), and kept in this folder alone:
rem the cache that all projects of a PC share holds them with other projects' folder names inside.
set VCPKG_BINARY_SOURCES=clear;files,%~dp0vcpkg_cache,readwrite
if not exist vcpkg_cache mkdir vcpkg_cache

set CHECKS=OFF
if /i "%~1"=="checks" set CHECKS=ON
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBRIDGE_CHECKS=%CHECKS% ^
  -DVCPKG_TARGET_TRIPLET=x64-windows-bridge -DVCPKG_HOST_TRIPLET=x64-windows-bridge ^
  -DVCPKG_OVERLAY_TRIPLETS="%~dp0triplets" -DCMAKE_TOOLCHAIN_FILE="%VCPKG%\scripts\buildsystems\vcpkg.cmake" || exit /b 1
cmake --build build || exit /b 1

rem (dist\ is just what goes into the archive)
if exist dist rd /s /q dist
cmake --install build --prefix dist >nul || exit /b 1
echo.
for %%f in (dist\*.exe) do echo %%~ff, %%~zf bytes
