@echo off
setlocal enabledelayedexpansion
chcp 65001 >nul

cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [ERROR] Visual Studio Installer vswhere.exe not found.
    exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    set "VS_PATH=%%i"
)

if not defined VS_PATH (
    echo [ERROR] Visual Studio with C++ build tools not found.
    exit /b 1
)

call "%VS_PATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [ERROR] Failed to initialize vcvars64 environment.
    exit /b 1
)

set "CMAKE_EXE=%VS_PATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE_EXE%" set "CMAKE_EXE=cmake"

set "NINJA_DIR=%VS_PATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
if exist "%NINJA_DIR%\ninja.exe" set "PATH=%NINJA_DIR%;%PATH%"

echo [1/2] Configuring CMake (Release x64, static /MT)...
where ninja >nul 2>&1
if not errorlevel 1 (
    "%CMAKE_EXE%" -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="/EHsc /utf-8"
) else (
    "%CMAKE_EXE%" -S . -B build -A x64
)
if errorlevel 1 exit /b 1

echo [2/2] Building DCscreenshot.exe and DCscreenshotSetup.exe...
"%CMAKE_EXE%" --build build --config Release --clean-first
if errorlevel 1 exit /b 1

echo.
echo [DONE] Build succeeded!
for %%A in ("%~dp0..") do set "ROOT_DIR=%%~fA"
echo   Portable EXE : %ROOT_DIR%\DCscreenshot.exe
echo   Installer    : %ROOT_DIR%\DCscreenshotSetup.exe
endlocal
