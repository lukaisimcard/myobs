@echo off
rem Starts myobs from the build folder (portable mode: settings stay in build_x64\rundir).
setlocal
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=RelWithDebInfo
set "BIN=%~dp0..\..\build_x64\rundir\%CONFIG%\bin\64bit"
if not exist "%BIN%\obs64.exe" (echo myobs is not built yet. Run myobs\scripts\build.bat first. & exit /b 1)
rem OBS must be started from its own folder so it finds its data files.
cd /d "%BIN%"
start "" obs64.exe
