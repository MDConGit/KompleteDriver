@echo off
rem Builds the test programs into tools\out.
where cl >nul 2>&1 || call "%~dp0..\vsenv.cmd" || exit /b 1
cd /d "%~dp0"
if not exist out mkdir out
for %%t in (ka6test asiotest looptest stresstest wasapitest winformat miditest) do (
  cl /nologo /std:c++17 /EHsc /W3 /O2 /MT /I ..\src\shared %%t.cpp /Fo:out\ /Fe:out\%%t.exe ole32.lib user32.lib advapi32.lib avrt.lib || exit /b 1
)
