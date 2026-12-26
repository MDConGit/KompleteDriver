@echo off
rem Builds Ka6Panel.exe, and Ka6PanelDemo.exe with a made-up device.
where cl >nul 2>&1 || call "%~dp0..\..\vsenv.cmd" || exit /b 1
cd /d %~dp0
set O=%~dp0..\vsfiles\out\Ka6Panel\x64\Release
if not exist %O%\demo mkdir %O%\demo
rc /nologo /fo %O%\Ka6Panel.res Ka6Panel.rc || exit /b 1
set F=/nologo /std:c++20 /EHsc /W4 /O2 /MT /guard:cf /DUNICODE /D_UNICODE /DNOMINMAX /I ..\shared Ka6Panel.cpp PanelLook.cpp PerformanceTest.cpp LowDelay.cpp %O%\Ka6Panel.res
cl %F% /Fo%O%\ /Fe%O%\Ka6Panel.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
cl %F% /DKA6_PANEL_DEMO /Fo%O%\demo\ /Fe%O%\demo\Ka6PanelDemo.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
