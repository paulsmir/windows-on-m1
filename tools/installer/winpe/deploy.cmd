@echo off
rem J313 unattended Windows deployment, run by autounattend.xml in the windowsPE pass.
rem It never selects a disk and never creates, deletes or converts a partition:
rem it formats only the two volumes that the macOS installer created and marked
rem (labels WINDOWS / WINESP, marker J313-TARGET.txt with this INSTALL_ID).
rem Every outcome ends in a shutdown so the USB is not booted again by accident.
setlocal EnableExtensions EnableDelayedExpansion

set "P=%~1"
if "%P%"=="" set "P=%~d0"
set "J=%P%\j313"
set "LOG=%J%\deploy.log"
if exist "%J%\DONE.txt" (
  echo deploy already completed on this media; remove the USB stick and power on.>>"%LOG%"
  goto :shutdown
)
if not exist "%J%\deploy.cfg" (echo missing deploy.cfg>>"%LOG%" & goto :fail)
call "%J%\deploy.cfg"
if "%INSTALL_ID%"=="" (echo deploy.cfg has no INSTALL_ID>>"%LOG%" & goto :fail)
if "%IMAGE_INDEX%"=="" (echo deploy.cfg has no IMAGE_INDEX>>"%LOG%" & goto :fail)
echo [%DATE% %TIME%] J313 deploy start, payload %P%, INSTALL_ID %INSTALL_ID%>>"%LOG%"

set "IMG=%P%\sources\install.wim"
if not exist "%IMG%" set "IMG=%P%\sources\install.esd"
if not exist "%IMG%" (echo no sources\install.wim or install.esd on %P%>>"%LOG%" & goto :fail)

rem --- find exactly one marked WINDOWS and one marked WINESP volume ------------
set "W=" & set "S=" & set "NW=0" & set "NS=0"
for %%L in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
  if /i not "%%L:"=="%P%" if exist "%%L:\J313-TARGET.txt" (
    find "INSTALL_ID=%INSTALL_ID%" "%%L:\J313-TARGET.txt" >nul 2>&1
    if not errorlevel 1 (
      vol %%L: 2>nul | find /i "is %TARGET_LABEL%" >nul && (set "W=%%L:" & set /a NW+=1)
      vol %%L: 2>nul | find /i "is %ESP_LABEL%" >nul && (set "S=%%L:" & set /a NS+=1)
    )
  )
)
echo marked target volumes: WINDOWS=%W% (%NW%) WINESP=%S% (%NS%)>>"%LOG%"
if not "%NW%"=="1" goto :fail
if not "%NS%"=="1" goto :fail
set "WFS=" & (fsutil fsinfo volumeinfo %W% | find /i "exFAT" >nul && set "WFS=1") & (fsutil fsinfo volumeinfo %W% | find /i "FAT32" >nul && set "WFS=1")
if not defined WFS (echo %W% is not the exFAT/FAT32 placeholder>>"%LOG%" & goto :fail)
fsutil fsinfo volumeinfo %S% | find /i "FAT32" >nul || (echo %S% is not the FAT32 placeholder>>"%LOG%" & goto :fail)

rem --- keep this machine's Wi-Fi/BT data (firmware from its own macOS, MAC/calibration) before the format
set "WX="
if exist "%S%\j313-wireless\wireless.cfg" (
  xcopy "%S%\j313-wireless" "X:\j313-wireless\" /E /I /Y >nul 2>&1 || goto :fail
  set "WX=1"
)
rem --- format the two placeholders ---------------------------------------------
format %W% /FS:NTFS /V:Windows /Q /Y >>"%LOG%" 2>&1 || goto :fail
format %S% /FS:FAT32 /V:WINESP /Q /Y >>"%LOG%" 2>&1 || goto :fail

rem --- apply the chosen edition -------------------------------------------------
dism /Apply-Image /ImageFile:"%IMG%" /Index:%IMAGE_INDEX% /ApplyDir:%W%\ /LogPath:"%J%\dism-apply.log" >>"%LOG%" 2>&1 || goto :fail
if not exist "%W%\Windows\System32\winload.efi" (echo winload.efi missing after apply>>"%LOG%" & goto :fail)

rem --- boot files: BCD on WINESP plus the architecture fallback loader Mu searches for
bcdboot %W%\Windows /s %S% /f UEFI /v >>"%LOG%" 2>&1 || goto :fail
if not exist "%S%\EFI\BOOT" mkdir "%S%\EFI\BOOT"
copy /y "%S%\EFI\Microsoft\Boot\bootmgfw.efi" "%S%\EFI\BOOT\BOOTAA64.EFI" >>"%LOG%" 2>&1 || goto :fail
bcdedit /store "%S%\EFI\Microsoft\Boot\BCD" /set {default} testsigning on >>"%LOG%" 2>&1 || goto :fail
bcdedit /store "%S%\EFI\Microsoft\Boot\BCD" /enum {default} >>"%LOG%" 2>&1

rem --- first-boot payload: drivers are installed online by SetupComplete (validated install paths)
xcopy "%J%\drivers" "%W%\ProgramData\J313\drivers\" /E /I /Y >>"%LOG%" 2>&1 || goto :fail
xcopy "%J%\firstboot" "%W%\ProgramData\J313\firstboot\" /E /I /Y >>"%LOG%" 2>&1 || goto :fail
copy /y "%J%\payload-manifest.json" "%W%\ProgramData\J313\payload-manifest.json" >>"%LOG%" 2>&1 || goto :fail
if defined WX (
  xcopy "X:\j313-wireless" "%W%\ProgramData\J313\wireless\" /E /I /Y >nul 2>&1 || goto :fail
  icacls "%W%\ProgramData\J313\wireless\secret" /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" "*S-1-5-32-544:(OI)(CI)F" >nul 2>&1 || goto :fail
  rmdir /S /Q "X:\j313-wireless"
  echo wireless data carried, secret ACL SYSTEM+Administrators>>"%LOG%"
)
if not exist "%W%\Windows\Setup\Scripts" mkdir "%W%\Windows\Setup\Scripts"
copy /y "%J%\firstboot\SetupComplete.cmd" "%W%\Windows\Setup\Scripts\SetupComplete.cmd" >>"%LOG%" 2>&1 || goto :fail

echo [%DATE% %TIME%] J313 deploy DONE>>"%LOG%"
echo INSTALL_ID=%INSTALL_ID% >"%J%\DONE.txt"
goto :shutdown

:fail
echo [%DATE% %TIME%] J313 deploy FAILED (see above); nothing after the failing step ran.>>"%LOG%"
:shutdown
wpeutil shutdown
exit /b 0
