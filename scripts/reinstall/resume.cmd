@echo off
rem Place at USB root; continue only the verified EXP343 post-apply state.
call "%~dp0J313-Reinstall\reinstall-windows.cmd" --resume-config
