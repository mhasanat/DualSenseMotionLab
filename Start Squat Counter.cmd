@echo off
cd /d "%~dp0"
if not exist "build\SquatCounter.exe" (
    echo Build the squat counter first by running build.ps1 in PowerShell.
    pause
    exit /b 1
)
start "" "build\SquatCounter.exe" %*
