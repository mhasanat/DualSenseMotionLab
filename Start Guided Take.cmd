@echo off
cd /d "%~dp0"
if not exist "build\DualSenseMotionLab.exe" (
    echo Build the lab first by running build.ps1 in PowerShell.
    pause
    exit /b 1
)
start "" "build\DualSenseMotionLab.exe" --guided
