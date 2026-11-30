@echo off
rem Sets up the portable build environment from tools\ (no system-wide install).
rem Used by build.bat; can also be "call"ed from a cmd window before running cmake by hand.
set "MYOBS_ROOT=%~dp0..\.."
for %%I in ("%MYOBS_ROOT%") do set "MYOBS_ROOT=%%~fI"
set "MYOBS_VS=%MYOBS_ROOT%\tools\vs"
if not exist "%MYOBS_VS%\myobs-vs-version.txt" (echo Build tools missing. Run myobs\scripts\setup.bat first. & exit /b 1)
set /p MYOBS_VS_VERSION=<"%MYOBS_VS%\myobs-vs-version.txt"

rem Tell CMake where the Visual Studio instance is (it is not registered with the VS installer).
set "CMAKE_GENERATOR=Visual Studio 18 2026"
set "CMAKE_GENERATOR_INSTANCE=%MYOBS_VS%,version=%MYOBS_VS_VERSION%"
rem OBS's 32-bit helper sub-builds do not pass a toolset, so set it for every configure.
set "CMAKE_GENERATOR_TOOLSET=v143"

rem Point CMake and MSBuild at the extracted Windows SDK instead of the registry.
set "CMAKE_WINDOWS_KITS_10_DIR=%MYOBS_VS%\sdk\Windows Kits\10"
set "WindowsSdkDir_10=%MYOBS_VS%\sdk\Windows Kits\10\"
set "UniversalCRTSdkDir_10=%MYOBS_VS%\sdk\Windows Kits\10\"
set "WindowsSdkDir=%MYOBS_VS%\sdk\Windows Kits\10\"
set "UniversalCRTSdkDir=%MYOBS_VS%\sdk\Windows Kits\10\"
set "UCRTContentRoot=%MYOBS_VS%\sdk\Windows Kits\10\"

set "PATH=%MYOBS_ROOT%\tools\venv\Scripts;%MYOBS_VS%\MSBuild\Current\Bin\amd64;%PATH%"
exit /b 0
