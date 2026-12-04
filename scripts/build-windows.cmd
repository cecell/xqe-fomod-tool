@echo off
rem Builds the C++ ModInstaller.Native for win-x64 with the MSVC 14.44 (v143) toolset
rem and runs the test suite. Usage: scripts\build-windows.cmd [--no-test]
setlocal
set "ROOT=%~dp0.."
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44 >nul
if errorlevel 1 exit /b 1
for /f "tokens=*" %%v in ('cl 2^>^&1 ^| findstr /c:"Version 19.44"') do set "CLVER=%%v"
if not defined CLVER (
  echo error: cl is not the 14.44 toolset
  exit /b 1
)
if not defined VCPKG_ROOT set "VCPKG_ROOT=C:\vcpkg"
if not defined VCPKG_MAX_CONCURRENCY set "VCPKG_MAX_CONCURRENCY=12"
cd /d "%ROOT%"
cmake --preset windows-release || exit /b 1
cmake --build --preset windows-release --parallel 12 || exit /b 1
if "%~1"=="--no-test" exit /b 0
"%ROOT%\build\windows-release\fomod-test.exe" --lib "%ROOT%\build\windows-release\ModInstaller.Native.dll" --data "%ROOT%\tests\data" --cases "%ROOT%\tests\cases"
