@echo off
rem Syntax / warning check of the myobs-filters C files without a full CMake build.
setlocal
set "ROOT=%~dp0..\..\.."
set "VS=%ROOT%\tools\vs"
for /d %%M in ("%VS%\VC\Tools\MSVC\*") do if exist "%%M\bin\Hostx64\x64\cl.exe" set "MSVC=%%M"
for /d %%K in ("%VS%\sdk\Windows Kits\10\Include\*") do set "KIT=%%K"
set "INCLUDE=%MSVC%\include;%KIT%\ucrt;%KIT%\um;%KIT%\shared"
cd /d "%~dp0.."
set RC=0
for %%f in (*.c) do (
  "%MSVC%\bin\Hostx64\x64\cl.exe" /nologo /Zs /W4 /std:c17 /I"%ROOT%\libobs" /I"%ROOT%\build_x64\config" /I"%ROOT%\deps\w32-pthreads" %%f || set RC=1
)
exit /b %RC%
