@echo off
rem Builds everything (Release, x64) into src\vsfiles\out and tools\out. Nothing is signed or installed.
setlocal
call "%~dp0vsenv.cmd" || exit /b 1
cd /d "%~dp0src"
set B=/nologo /m /v:minimal /p:Configuration=Release /p:Platform=x64 /p:SignMode=Off
for %%s in (uac2-driver\USBAudioAcxDriver.sln uac2-asio\USBAsio.sln) do (
  msbuild %%s /nologo /v:minimal /t:Restore /p:RestorePackagesConfig=true || exit /b 1
  msbuild %%s %B% || exit /b 1
)
msbuild ka6-midi\Ka6Midi.vcxproj %B% || exit /b 1
call ka6-panel\build.cmd || exit /b 1
call "%~dp0tools\build.cmd" || exit /b 1
echo Done.
