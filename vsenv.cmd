@echo off
rem Finds Visual Studio and sets up its 64-bit command line.
set "VSROOT="
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -version [17.0^,18.0^) -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT (echo Visual Studio 2022 with C++ was not found.& exit /b 1)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
