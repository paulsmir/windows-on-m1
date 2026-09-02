@echo off
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File C:\J313-Reinstall\configure-first-boot.ps1
set "RC=%ERRORLEVEL%"
>C:\J313-Reinstall\setupcomplete-exit.txt echo %RC%
exit /b 0
