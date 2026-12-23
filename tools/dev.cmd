@echo off
rem Runs a command inside the MSVC x64 build environment:  tools\dev.cmd cmake --build build\release
rem Machine-specific paths go into tools\local.cmd (see tools\local.example.cmd).
setlocal
rem Non-English compilers print the names of included files in the console code page; Ninja and CMake expect UTF-8.
rem Without this, a changed header does not rebuild the files that include it.
chcp 65001 >nul
if exist "%~dp0local.cmd" call "%~dp0local.cmd"
if defined BARLINE_VCVARS goto :have
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "BARLINE_VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
:have
if not exist "%BARLINE_VCVARS%" (
  echo MSVC not found. Install Visual Studio 2022 Build Tools or set BARLINE_VCVARS in tools\local.cmd
  exit /b 1
)
if not defined VSCMD_ARG_TGT_ARCH call "%BARLINE_VCVARS%" >nul 2>&1
if defined BARLINE_CMAKE set "PATH=%BARLINE_CMAKE%;%PATH%"
if defined BARLINE_NINJA set "PATH=%BARLINE_NINJA%;%PATH%"
%*
exit /b %ERRORLEVEL%
