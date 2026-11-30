@echo off
rem Builds myobs. Result: build_x64\rundir\RelWithDebInfo\bin\64bit\obs64.exe
rem The first run also downloads OBS's prebuilt dependencies (FFmpeg, Qt, CEF) into .deps.
setlocal
cd /d "%~dp0..\.."
call myobs\scripts\env.bat || exit /b 1
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=RelWithDebInfo

rem "-T v143": the preset asks for "v143,version=14.44", which CMake cannot resolve for a
rem Visual Studio folder that is not registered with the VS installer. tools\vs only
rem contains 14.44, so plain v143 selects the same compiler.
cmake --preset windows-x64 -T v143 || exit /b 1
cmake --build --preset windows-x64 --config %CONFIG% -- /m /nologo /v:minimal || exit /b 1

rem Portable mode: settings and logs stay in the build folder, not in %%APPDATA%%.
echo.> "build_x64\rundir\%CONFIG%\portable_mode.txt"
echo.
echo Build finished. Run: myobs\scripts\run.bat
