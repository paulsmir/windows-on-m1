@echo off
rem Runs once as SYSTEM after Windows Setup (%WINDIR%\Setup\Scripts\SetupComplete.cmd).
rem Not run by Windows when the image uses an OEM product key (Microsoft documentation).
if not exist C:\ProgramData\J313\logs mkdir C:\ProgramData\J313\logs
powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\ProgramData\J313\firstboot\firstboot.ps1 >C:\ProgramData\J313\logs\firstboot.log 2>&1
exit /b 0
