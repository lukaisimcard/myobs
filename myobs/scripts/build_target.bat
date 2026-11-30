@echo off
rem Only this project is built (dependencies are not rebuilt, so locked rundir DLLs of a running myobs do not stop it).
rem Builds only one target (default myobs-vfx) without the full solution. Run via with_lock.bat.
setlocal
cd /d "%~dp0..\.."
call myobs\scripts\env.bat || exit /b 1
set TARGET=%1
if "%TARGET%"=="" set TARGET=myobs-vfx
cmake --build --preset windows-x64 --config RelWithDebInfo --target %TARGET% -- /m /nologo /v:minimal /p:BuildProjectReferences=false || exit /b 1
