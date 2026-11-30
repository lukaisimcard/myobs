@echo off
rem One-time setup: downloads the build tools myobs needs into the "tools" folder.
rem Nothing is installed system-wide. Needs Python 3.12+ and Git.
setlocal
cd /d "%~dp0..\.."

where python >nul 2>&1 || (echo Python not found. Install it from https://www.python.org/downloads/ and tick "Add python.exe to PATH". & exit /b 1)
where git >nul 2>&1 || (echo Git not found. Install it from https://git-scm.com/download/win & exit /b 1)

echo [1/3] Fetching OBS submodules
git submodule update --init --recursive || exit /b 1

if not exist tools\venv\Scripts\python.exe (
    echo [2/3] Creating Python environment with CMake
    python -m venv tools\venv || exit /b 1
)
tools\venv\Scripts\python -m pip install --quiet --upgrade "cmake>=4.2" || exit /b 1

if not exist tools\vs\myobs-vs-version.txt (
    echo [3/3] Downloading Visual Studio Build Tools into tools\vs. You will be asked to accept Microsoft's licence.
    tools\venv\Scripts\python myobs\scripts\get_vs.py || exit /b 1
) else echo [3/3] Build tools already present

echo.
echo Setup finished. Now run myobs\scripts\build.bat
