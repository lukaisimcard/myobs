@echo off
rem Builds and runs the Auto Level DSP unit test (test\autolevel_test.c) with the bundled MSVC.
setlocal
set "ROOT=%~dp0..\..\.."
set "VS=%ROOT%\tools\vs"
for /d %%M in ("%VS%\VC\Tools\MSVC\*") do if exist "%%M\bin\Hostx64\x64\cl.exe" set "MSVC=%%M"
for /d %%K in ("%VS%\sdk\Windows Kits\10\Include\*") do set "KIT=%%K" & set "KITV=%%~nxK"
set "KITLIB=%VS%\sdk\Windows Kits\10\Lib\%KITV%"
set "INCLUDE=%MSVC%\include;%KIT%\ucrt;%KIT%\um;%KIT%\shared"
set "LIB=%MSVC%\lib\x64;%KITLIB%\ucrt\x64;%KITLIB%\um\x64"
if not exist "%ROOT%\.cache" mkdir "%ROOT%\.cache"
cd /d "%ROOT%\.cache"
"%MSVC%\bin\Hostx64\x64\cl.exe" /nologo /W4 /O2 /std:c17 "%~dp0autolevel_test.c" /Fe:autolevel_test.exe || exit /b 1
autolevel_test.exe
