@echo off
cd /d "%~dp0"
where py >nul 2>nul
if errorlevel 1 (
  echo Install Python 3.10 or newer from python.org, then reopen this launcher.
  pause
  exit /b 1
)
py -3 recorder.py --open
pause
