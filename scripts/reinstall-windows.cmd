@echo off
setlocal EnableExtensions EnableDelayedExpansion

rem Guarded Windows redeployment for WinPE on Apple Silicon.
rem The partition table is never modified. Volumes are identified by content
rem and exact labels because WinPE drive letters can change between boots.

set "SOURCE_DRIVE="
set "WINDOWS_DRIVE="
set "WINESP_DRIVE="
set "SOURCE_VOLUME="
set "WINDOWS_VOLUME="
set "WINESP_VOLUME="
set "WINDOWS_FILESYSTEM="
set "WINESP_FILESYSTEM="
set "WINESP_MOUNT_LETTER="
set "LIST_VOLUMES_DISKPART=%TEMP%\reinstall-windows-list-volumes.txt"
set "MOUNT_WINESP_DISKPART=%TEMP%\reinstall-windows-mount-winesp.txt"
set "DETAIL_WINDOWS_DISKPART=%TEMP%\reinstall-windows-detail-windows.txt"
set "DETAIL_WINESP_DISKPART=%TEMP%\reinstall-windows-detail-winesp.txt"
set "DETAIL_SOURCE_DISKPART=%TEMP%\reinstall-windows-detail-source.txt"
set "DETAIL_TARGET_DISKPART=%TEMP%\reinstall-windows-detail-target-disk.txt"
set "DETAIL_TARGET_OUTPUT=%TEMP%\reinstall-windows-detail-target-disk-output.txt"
set /a SOURCE_COUNT=0
set /a WINDOWS_COUNT=0
set /a WINESP_COUNT=0

echo ============================================================
echo Guarded Windows reinstall - discovery only
echo ============================================================
echo Scanning mounted volumes...

for %%L in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
    if exist "%%L:\sources\install.wim" (
        set /a SOURCE_COUNT+=1
        set "SOURCE_DRIVE=%%L:"
    )
    set "VOLUME_LABEL="
    for /f "tokens=1-5,*" %%A in ('vol %%L: 2^>nul') do (
        if /i "%%A %%B %%C %%D %%E"=="Volume in drive %%L is" set "VOLUME_LABEL=%%F"
    )
    if /i "!VOLUME_LABEL!"=="Windows" (
        set /a WINDOWS_COUNT+=1
        set "WINDOWS_DRIVE=%%L:"
    )
    if /i "!VOLUME_LABEL!"=="WINESP" (
        set "WINESP_DRIVE=%%L:"
    )
)

rem DiskPart sees hidden volumes that have no drive letter. Count the exact
rem WINESP label across all volumes so a stale or duplicate ESP cannot be used.
>"!LIST_VOLUMES_DISKPART!" echo list volume
for /f "tokens=1-5" %%A in ('diskpart /s "!LIST_VOLUMES_DISKPART!" 2^>nul') do (
    if /i "%%A"=="Volume" (
        if /i "%%C"=="!SOURCE_DRIVE:~0,1!" set "SOURCE_VOLUME=%%B"
        if /i "%%C"=="!WINDOWS_DRIVE:~0,1!" (
            set "WINDOWS_VOLUME=%%B"
            set "WINDOWS_FILESYSTEM=%%E"
        )
        if /i "%%C"=="WINESP" (
            set /a WINESP_COUNT+=1
            set "WINESP_VOLUME=%%B"
            set "WINESP_FILESYSTEM=%%D"
        )
        if /i "%%D"=="WINESP" (
            set /a WINESP_COUNT+=1
            set "WINESP_VOLUME=%%B"
            set "WINESP_FILESYSTEM=%%E"
        )
    )
)
del /q "!LIST_VOLUMES_DISKPART!" >nul 2>&1

if not "!WINESP_COUNT!"=="1" (
    echo ERROR: expected exactly one volume with the exact label WINESP.
    echo Found: !WINESP_COUNT!
    exit /b 12
)

rem A hidden EFI system partition normally has no letter in WinPE. Assign a
rem free temporary letter; this mounts the existing volume but does not alter
rem the partition table or format anything.
if not defined WINESP_DRIVE (
    for %%L in (S R Q P O N M L K J I H G F E D C) do (
        if not defined WINESP_MOUNT_LETTER (
            if exist "%%L:\NUL" (
                rem Letter is already in use.
            ) else (
                set "WINESP_MOUNT_LETTER=%%L"
            )
        )
    )
    if not defined WINESP_MOUNT_LETTER (
        echo ERROR: no free drive letter is available to mount WINESP.
        exit /b 16
    )
    >"!MOUNT_WINESP_DISKPART!" echo select volume !WINESP_VOLUME!
    >>"!MOUNT_WINESP_DISKPART!" echo assign letter=!WINESP_MOUNT_LETTER!
    diskpart /s "!MOUNT_WINESP_DISKPART!"
    if errorlevel 1 (
        set "MOUNT_ERROR=!ERRORLEVEL!"
        del /q "!MOUNT_WINESP_DISKPART!" >nul 2>&1
        echo ERROR: could not mount WINESP. DiskPart exit code: !MOUNT_ERROR!
        exit /b 17
    )
    del /q "!MOUNT_WINESP_DISKPART!" >nul 2>&1
    set "WINESP_DRIVE=!WINESP_MOUNT_LETTER!:"

    set "VOLUME_LABEL="
    for /f "tokens=1-5,*" %%A in ('vol !WINESP_DRIVE! 2^>nul') do (
        if /i "%%A %%B %%C %%D %%E"=="Volume in drive !WINESP_MOUNT_LETTER! is" set "VOLUME_LABEL=%%F"
    )
    if /i not "!VOLUME_LABEL!"=="WINESP" (
        echo ERROR: mounted volume did not verify as exact label WINESP.
        exit /b 18
    )
)

if not "!SOURCE_COUNT!"=="1" (
    echo ERROR: expected exactly one volume containing sources\install.wim.
    echo Found: !SOURCE_COUNT!
    exit /b 10
)
if not "!WINDOWS_COUNT!"=="1" (
    echo ERROR: expected exactly one volume with the exact label Windows.
    echo Found: !WINDOWS_COUNT!
    exit /b 11
)
if /I "!SOURCE_DRIVE!"=="!WINDOWS_DRIVE!" (
    echo ERROR: installer source and Windows target resolve to the same volume.
    exit /b 13
)
if /I "!SOURCE_DRIVE!"=="!WINESP_DRIVE!" (
    echo ERROR: installer source and WINESP target resolve to the same volume.
    exit /b 14
)
if /I "!WINDOWS_DRIVE!"=="!WINESP_DRIVE!" (
    echo ERROR: Windows and WINESP resolve to the same volume.
    exit /b 15
)
if /i not "!WINDOWS_FILESYSTEM!"=="NTFS" (
    echo ERROR: Windows target must currently use NTFS.
    exit /b 19
)
if /i not "!WINESP_FILESYSTEM!"=="FAT32" (
    echo ERROR: WINESP target must currently use FAT32.
    exit /b 20
)

rem Prove the installer and both target volumes have the required relationship
rem before preserving evidence or showing the destructive confirmation. DiskPart
rem output is intentionally parsed only as the English WinPE selected-disk rows.
if not defined SOURCE_VOLUME (
    echo ERROR: DiskPart could not resolve the installer source volume.
    exit /b 25
)
if not defined WINDOWS_VOLUME (
    echo ERROR: DiskPart could not resolve the Windows target volume.
    exit /b 26
)

>"!DETAIL_WINDOWS_DISKPART!" echo select volume !WINDOWS_VOLUME!
>>"!DETAIL_WINDOWS_DISKPART!" echo detail volume
>"!DETAIL_WINESP_DISKPART!" echo select volume !WINESP_VOLUME!
>>"!DETAIL_WINESP_DISKPART!" echo detail volume
>"!DETAIL_SOURCE_DISKPART!" echo select volume !SOURCE_VOLUME!
>>"!DETAIL_SOURCE_DISKPART!" echo detail volume

set /a WINDOWS_TARGET_DISK_COUNT=0
set /a WINESP_TARGET_DISK_COUNT=0
set /a SOURCE_TARGET_DISK_COUNT=0
set "WINDOWS_TARGET_DISK="
set "WINESP_TARGET_DISK="
set "SOURCE_TARGET_DISK="
for /f "tokens=1,2,3" %%A in ('diskpart /s "!DETAIL_WINDOWS_DISKPART!" 2^>nul') do (
    if /i "%%A"=="*" if /i "%%B"=="Disk" (
        set "DISK_REMAINDER="
        for /f "delims=0123456789" %%D in ("%%C") do set "DISK_REMAINDER=%%D"
        if not defined DISK_REMAINDER (
            set /a WINDOWS_TARGET_DISK_COUNT+=1
            set "WINDOWS_TARGET_DISK=%%C"
        )
    )
)
for /f "tokens=1,2,3" %%A in ('diskpart /s "!DETAIL_WINESP_DISKPART!" 2^>nul') do (
    if /i "%%A"=="*" if /i "%%B"=="Disk" (
        set "DISK_REMAINDER="
        for /f "delims=0123456789" %%D in ("%%C") do set "DISK_REMAINDER=%%D"
        if not defined DISK_REMAINDER (
            set /a WINESP_TARGET_DISK_COUNT+=1
            set "WINESP_TARGET_DISK=%%C"
        )
    )
)
for /f "tokens=1,2,3" %%A in ('diskpart /s "!DETAIL_SOURCE_DISKPART!" 2^>nul') do (
    if /i "%%A"=="*" if /i "%%B"=="Disk" (
        set "DISK_REMAINDER="
        for /f "delims=0123456789" %%D in ("%%C") do set "DISK_REMAINDER=%%D"
        if not defined DISK_REMAINDER (
            set /a SOURCE_TARGET_DISK_COUNT+=1
            set "SOURCE_TARGET_DISK=%%C"
        )
    )
)
del /q "!DETAIL_WINDOWS_DISKPART!" "!DETAIL_WINESP_DISKPART!" "!DETAIL_SOURCE_DISKPART!" >nul 2>&1

if not "!WINDOWS_TARGET_DISK_COUNT!"=="1" (
    echo ERROR: expected exactly one Disk ### row for the Windows target volume.
    exit /b 27
)
if not "!WINESP_TARGET_DISK_COUNT!"=="1" (
    echo ERROR: expected exactly one Disk ### row for the WINESP target volume.
    exit /b 28
)
if not "!SOURCE_TARGET_DISK_COUNT!"=="1" (
    echo ERROR: expected exactly one Disk ### row for the installer source volume.
    exit /b 29
)
set "TARGET_DISK=!WINDOWS_TARGET_DISK!"
if not "!WINDOWS_TARGET_DISK!"=="!WINESP_TARGET_DISK!" (
    echo ERROR: Windows and WINESP targets are not on the same disk.
    exit /b 30
)
if "!SOURCE_TARGET_DISK!"=="!TARGET_DISK!" (
    echo ERROR: installer source volume is on the target disk.
    exit /b 31
)
>"!DETAIL_TARGET_DISKPART!" echo select disk !TARGET_DISK!
>>"!DETAIL_TARGET_DISKPART!" echo detail disk
set /a TARGET_DISK_NVME_COUNT=0
set /a TARGET_DISK_MODEL_COUNT=0
diskpart /s "!DETAIL_TARGET_DISKPART!" >"!DETAIL_TARGET_OUTPUT!" 2>&1
if errorlevel 1 (
    del /q "!DETAIL_TARGET_DISKPART!" "!DETAIL_TARGET_OUTPUT!" >nul 2>&1
    echo ERROR: DiskPart could not inspect the target disk.
    exit /b 34
)
for /f "usebackq tokens=1,2,*" %%A in ("!DETAIL_TARGET_OUTPUT!") do (
    if /i "%%A"=="Type" if "%%B"==":" if /i "%%C"=="NVMe" set /a TARGET_DISK_NVME_COUNT+=1
)
for /f "usebackq delims=" %%A in ("!DETAIL_TARGET_OUTPUT!") do (
    if /i "%%A"=="m1n1 Apple ANS NVMe bridge" set /a TARGET_DISK_MODEL_COUNT+=1
)
del /q "!DETAIL_TARGET_DISKPART!" "!DETAIL_TARGET_OUTPUT!" >nul 2>&1
if not "!TARGET_DISK_NVME_COUNT!"=="1" (
    echo ERROR: target disk is not exactly one internal NVMe disk.
    exit /b 34
)
if not "!TARGET_DISK_MODEL_COUNT!"=="1" (
    echo ERROR: target disk is not the m1n1 Apple ANS NVMe bridge.
    exit /b 35
)

set "WIM_FILE=!SOURCE_DRIVE!\sources\install.wim"
set "LOG_FILE=!SOURCE_DRIVE!\windows-reinstall.log"
set "DISM_LOG=!SOURCE_DRIVE!\windows-reinstall-dism.log"

echo.
echo Installer source : !SOURCE_DRIVE!  ^(!WIM_FILE!^)
echo Windows target   : !WINDOWS_DRIVE!  ^(exact label Windows^)
echo EFI target       : !WINESP_DRIVE!  ^(exact label WINESP^)
echo.
vol !SOURCE_DRIVE!
dir !WIM_FILE!
vol !WINDOWS_DRIVE!
dir !WINDOWS_DRIVE!\
vol !WINESP_DRIVE!
dir !WINESP_DRIVE!\

echo.
echo Available Windows images:
dism /Get-WimInfo /WimFile:"!WIM_FILE!"
if errorlevel 1 (
    echo ERROR: DISM could not read the installer image.
    exit /b 20
)

echo.
set "IMAGE_INDEX="
set /p "IMAGE_INDEX=Enter the image index to install: "
if not defined IMAGE_INDEX (
    echo ERROR: no image index was entered.
    exit /b 21
)
set "INDEX_REMAINDER="
rem With digits as delimiters, FOR emits a token only when a non-digit is
rem present. Unlike repeated delayed substitutions, this works in minimal
rem WinPE cmd.exe and leaves a valid index such as 3 unchanged.
for /f "delims=0123456789" %%D in ("!IMAGE_INDEX!") do set "INDEX_REMAINDER=%%D"
if defined INDEX_REMAINDER (
    echo ERROR: the image index must be a positive integer.
    exit /b 22
)
if "!IMAGE_INDEX!"=="0" (
    echo ERROR: the image index must be a positive integer.
    exit /b 22
)

rem Validate the requested index while the operation is still non-destructive.
dism /Get-WimInfo /WimFile:"!WIM_FILE!" /Index:!IMAGE_INDEX!
if errorlevel 1 (
    echo ERROR: image index !IMAGE_INDEX! is not valid for this WIM.
    exit /b 23
)

set "EVIDENCE_STAMP=%DATE:/=-%-%TIME::=-%"
set "EVIDENCE_STAMP=!EVIDENCE_STAMP: =0!"
set "EVIDENCE_ROOT=!SOURCE_DRIVE!\J313-Reinstall-Evidence\!EVIDENCE_STAMP!"
if not exist "!EVIDENCE_ROOT!\" mkdir "!EVIDENCE_ROOT!"
if errorlevel 1 (
    echo ERROR: could not create the pre-reinstall evidence directory.
    exit /b 32
)

echo.
echo PHASE: preserve pre-reinstall evidence
>"!EVIDENCE_ROOT!\manifest.txt" echo Pre-reinstall evidence manifest
>>"!EVIDENCE_ROOT!\manifest.txt" echo Source=!SOURCE_DRIVE!
>>"!EVIDENCE_ROOT!\manifest.txt" echo Windows=!WINDOWS_DRIVE!
>>"!EVIDENCE_ROOT!\manifest.txt" echo WINESP=!WINESP_DRIVE!
>>"!EVIDENCE_ROOT!\manifest.txt" echo TargetDisk=!TARGET_DISK!
mkdir "!EVIDENCE_ROOT!\Hives" >nul 2>&1
for %%H in (SYSTEM SOFTWARE DEFAULT SAM SECURITY) do (
    if not exist "!WINDOWS_DRIVE!\Windows\System32\Config\%%H" goto :evidence_failed
    copy /b "!WINDOWS_DRIVE!\Windows\System32\Config\%%H" "!EVIDENCE_ROOT!\Hives\%%H" >nul
    if errorlevel 1 goto :evidence_failed
    >>"!EVIDENCE_ROOT!\manifest.txt" echo %%H=COPIED
)
for %%H in (SYSTEM SOFTWARE DEFAULT SAM SECURITY) do (
    for %%L in (LOG1 LOG2) do (
        if exist "!WINDOWS_DRIVE!\Windows\System32\Config\%%H.%%L" (
            copy /b "!WINDOWS_DRIVE!\Windows\System32\Config\%%H.%%L" "!EVIDENCE_ROOT!\Hives\%%H.%%L" >nul
            if errorlevel 1 goto :evidence_failed
            >>"!EVIDENCE_ROOT!\manifest.txt" echo %%H.%%L=COPIED
        ) else (
            >>"!EVIDENCE_ROOT!\manifest.txt" echo %%H.%%L=ABSENT
        )
    )
)
mkdir "!EVIDENCE_ROOT!\WINESP" >nul 2>&1
if not exist "!WINESP_DRIVE!\EFI\Microsoft\Boot\BCD" goto :evidence_failed
copy /b "!WINESP_DRIVE!\EFI\Microsoft\Boot\BCD" "!EVIDENCE_ROOT!\WINESP\BCD" >nul
if errorlevel 1 goto :evidence_failed
>>"!EVIDENCE_ROOT!\manifest.txt" echo BCD=COPIED

if exist "!WINDOWS_DRIVE!\Windows\MEMORY.DMP" (
    for %%F in ("!WINDOWS_DRIVE!\Windows\MEMORY.DMP") do >>"!EVIDENCE_ROOT!\manifest.txt" echo MEMORY.DMP=METADATA size=%%~zF modified=%%~tF
) else (
    >>"!EVIDENCE_ROOT!\manifest.txt" echo MEMORY.DMP=ABSENT
)
call :copy_optional_directory "!WINDOWS_DRIVE!\Windows\Minidump" "!EVIDENCE_ROOT!\Minidump" "Minidump"
if errorlevel 1 goto :evidence_failed
set "EXP305_FOUND=0"
for /d %%D in ("!WINDOWS_DRIVE!\EXP305*") do (
    if exist "%%~fD\NUL" (
        set "EXP305_FOUND=1"
        call :copy_optional_directory "%%~fD" "!EVIDENCE_ROOT!\%%~nxD" "%%~nxD"
        if errorlevel 1 goto :evidence_failed
    )
)
if "!EXP305_FOUND!"=="0" >>"!EVIDENCE_ROOT!\manifest.txt" echo EXP305*=ABSENT
call :copy_optional_directory "!WINDOWS_DRIVE!\EXP316-pre-vss-restore" "!EVIDENCE_ROOT!\EXP316-pre-vss-restore" "EXP316-pre-vss-restore"
if errorlevel 1 goto :evidence_failed

if not exist "!EVIDENCE_ROOT!\manifest.txt" goto :evidence_failed
for %%H in (SYSTEM SOFTWARE DEFAULT SAM SECURITY) do (
    if not exist "!EVIDENCE_ROOT!\Hives\%%H" goto :evidence_failed
)
if not exist "!EVIDENCE_ROOT!\WINESP\BCD" goto :evidence_failed
set "EVIDENCE_HASHES=%TEMP%\reinstall-windows-evidence-sha256.txt"
del /q "!EVIDENCE_HASHES!" >nul 2>&1
for /r "!EVIDENCE_ROOT!" %%F in (*) do certutil -hashfile "%%F" SHA256 >>"!EVIDENCE_HASHES!"
if errorlevel 1 goto :evidence_failed
move /y "!EVIDENCE_HASHES!" "!EVIDENCE_ROOT!\SHA256.txt" >nul
if errorlevel 1 goto :evidence_failed

echo.
echo WARNING: all files on !WINDOWS_DRIVE! ^(Windows^) and !WINESP_DRIVE! ^(WINESP^) will be erased.
echo Apple, Asahi, recovery, and all other partitions will remain untouched.
set "CONFIRM="
set /p "CONFIRM=Type ERASE WINDOWS exactly to continue: "
if not "!CONFIRM!"=="ERASE WINDOWS" (
    echo Cancelled. No destructive command was run.
    exit /b 24
)

set "OS_DISKPART=%TEMP%\reinstall-windows-os.txt"
set "ESP_DISKPART=%TEMP%\reinstall-windows-esp.txt"

>"!LOG_FILE!" echo Guarded Windows reinstall
call :log "Source: !SOURCE_DRIVE!"
call :log "Windows target: !WINDOWS_DRIVE!"
call :log "WINESP target: !WINESP_DRIVE!"
call :log "Image index: !IMAGE_INDEX!"
call :log "Confirmation accepted"

rem These files are created only after the literal confirmation succeeds.
>"!OS_DISKPART!" echo select volume !WINDOWS_DRIVE:~0,1!
>>"!OS_DISKPART!" echo format fs=ntfs quick label=Windows override
>"!ESP_DISKPART!" echo select volume !WINESP_DRIVE:~0,1!
>>"!ESP_DISKPART!" echo format fs=fat32 quick label=WINESP override

echo.
echo PHASE: format Windows volume
call :log "PHASE: format Windows volume"
diskpart /s "!OS_DISKPART!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=format Windows volume"
    goto :failed
)
call :log "Exit code: 0"

echo.
echo PHASE: format WINESP volume
call :log "PHASE: format WINESP volume"
diskpart /s "!ESP_DISKPART!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=format WINESP volume"
    goto :failed
)
call :log "Exit code: 0"

if not exist "X:\Scratch\" mkdir "X:\Scratch"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create DISM scratch directory"
    goto :failed
)

echo.
echo PHASE: apply Windows image
call :log "PHASE: apply Windows image"
dism /Apply-Image /ImageFile:"!WIM_FILE!" /Index:!IMAGE_INDEX! /ApplyDir:!WINDOWS_DRIVE!\ /ScratchDir:"X:\Scratch" /LogPath:"!DISM_LOG!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=apply Windows image"
    goto :failed
)
call :log "Exit code: 0"

echo.
echo PHASE: create Microsoft UEFI boot files
call :log "PHASE: create Microsoft UEFI boot files"
bcdboot "!WINDOWS_DRIVE!\Windows" /s !WINESP_DRIVE! /f UEFI /v
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create Microsoft UEFI boot files"
    goto :failed
)
call :log "Exit code: 0"

if not exist "!WINESP_DRIVE!\EFI\BOOT\" mkdir "!WINESP_DRIVE!\EFI\BOOT"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create fallback boot directory"
    goto :failed
)

echo.
echo PHASE: create ARM64 fallback loader
call :log "PHASE: create ARM64 fallback loader"
copy /y "!WINESP_DRIVE!\EFI\Microsoft\Boot\bootmgfw.efi" "!WINESP_DRIVE!\EFI\BOOT\BOOTAA64.EFI"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create ARM64 fallback loader"
    goto :failed
)
call :log "Exit code: 0"

goto :verify_artifacts

:verify_artifacts
echo.
echo PHASE: verify installed boot artifacts
call :log "PHASE: verify installed boot artifacts"
if not exist "!WINDOWS_DRIVE!\Windows\System32\winload.efi" (
    set "FAIL_CODE=31"
    set "FAIL_PHASE=verify winload.efi"
    goto :failed
)
if not exist "!WINESP_DRIVE!\EFI\Microsoft\Boot\BCD" (
    set "FAIL_CODE=32"
    set "FAIL_PHASE=verify BCD"
    goto :failed
)
if not exist "!WINESP_DRIVE!\EFI\BOOT\BOOTAA64.EFI" (
    set "FAIL_CODE=33"
    set "FAIL_PHASE=verify BOOTAA64.EFI"
    goto :failed
)
call :log "Exit code: 0"
call :log "RESULT: SUCCESS"
echo.
echo ============================================================
echo RESULT: SUCCESS
echo Windows was redeployed and ARM64 UEFI boot files were rebuilt.
echo Log: !LOG_FILE!
echo Remove the installer USB before booting Windows.
echo ============================================================
del /q "!OS_DISKPART!" "!ESP_DISKPART!" >nul 2>&1
exit /b 0

:failed
if not defined FAIL_CODE set "FAIL_CODE=1"
if not defined FAIL_PHASE set "FAIL_PHASE=unknown"
call :log "Exit code: !FAIL_CODE!"
call :log "RESULT: FAILED - !FAIL_PHASE!"
echo.
echo RESULT: FAILED
echo Phase: !FAIL_PHASE!
echo Exit code: !FAIL_CODE!
echo Main log: !LOG_FILE!
echo DISM log: !DISM_LOG!
del /q "!OS_DISKPART!" "!ESP_DISKPART!" >nul 2>&1
exit /b !FAIL_CODE!

:evidence_failed
echo ERROR: required pre-reinstall evidence could not be preserved.
echo Evidence directory: !EVIDENCE_ROOT!
exit /b 33

:copy_optional_directory
if not exist "%~1\NUL" (
    >>"!EVIDENCE_ROOT!\manifest.txt" echo %~3=ABSENT
    exit /b 0
)
robocopy "%~1" "%~2" /E /COPY:DAT /DCOPY:T /R:1 /W:1 >nul
if errorlevel 8 (
    >>"!EVIDENCE_ROOT!\manifest.txt" echo %~3=COPY_FAILED
    exit /b 1
)
>>"!EVIDENCE_ROOT!\manifest.txt" echo %~3=COPIED
exit /b 0

:log
>>"!LOG_FILE!" echo %~1
exit /b 0
