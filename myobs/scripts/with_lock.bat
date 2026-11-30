@echo off
rem Runs a command while holding the shared myobs lock, so parallel agents never build
rem or launch myobs at the same time (MSBuild and the running exe lock the same files).
rem Usage: myobs\scripts\with_lock.bat <command...>
rem    eg: myobs\scripts\with_lock.bat myobs\scripts\build.bat
rem If a lock is left behind by a killed process, delete .cache\myobs.lock
setlocal
cd /d "%~dp0..\.."
if not exist .cache mkdir .cache
set LOCK=.cache\myobs.lock
:wait
mkdir "%LOCK%" 2>nul || (timeout /t 5 /nobreak >nul & goto wait)
echo %DATE% %TIME% %*> "%LOCK%\owner.txt"
call %*
set RC=%ERRORLEVEL%
rmdir /s /q "%LOCK%"
exit /b %RC%
