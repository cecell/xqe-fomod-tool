@echo off
rem Builds xqe-fomod-tool for win-x64 with the MSVC 14.44 (v143) toolset and runs the
rem test suite. Usage: scripts\build-windows.cmd [--no-test]
rem Visual Studio is found with vswhere (any edition with the C++ tools); set VSDIR to
rem pick one. MSVC_TOOLSET overrides the toolset version (default 14.44).
setlocal
set "ROOT=%~dp0.."
if not defined MSVC_TOOLSET set "MSVC_TOOLSET=14.44"
if not defined VSDIR (
  for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
)
if not defined VSDIR (
  echo error: no Visual Studio with the C++ tools found
  exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=%MSVC_TOOLSET% >nul
if errorlevel 1 exit /b 1
set "CLVER="
for /f "tokens=*" %%v in ('cl 2^>^&1 ^| findstr /c:"Version 19.44"') do set "CLVER=%%v"
if not defined CLVER (
  echo error: cl is not the %MSVC_TOOLSET% toolset
  exit /b 1
)
echo %CLVER%
if not defined VCPKG_ROOT set "VCPKG_ROOT=C:\vcpkg"
if not defined VCPKG_MAX_CONCURRENCY set "VCPKG_MAX_CONCURRENCY=12"
cd /d "%ROOT%"
cmake --preset windows-release || exit /b 1
cmake --build --preset windows-release --parallel %VCPKG_MAX_CONCURRENCY% || exit /b 1
if "%~1"=="--no-test" exit /b 0
"%ROOT%\build\windows-release\fomod-test.exe" --lib "%ROOT%\build\windows-release\ModInstaller.Native.dll" --data "%ROOT%\tests\data" --cases "%ROOT%\tests\cases" --expect "%ROOT%\tests\reference\records.jsonl"
