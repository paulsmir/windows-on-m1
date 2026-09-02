@echo off
setlocal EnableExtensions EnableDelayedExpansion

if not "%~1"=="" if /i not "%~1"=="--resume-config" (
    echo ERROR: unsupported mode. No operation performed.
    exit /b 2
)

rem Guarded Windows redeployment for WinPE on Apple Silicon.
rem The partition table is never modified. Volumes are identified by content
rem and exact labels because WinPE drive letters can change between boots.

rem Resolve the payload beside this batch file so manual USB-root launches do
rem not depend on the current working directory or a fixed WinPE drive letter.
set "PAYLOAD_ROOT="
for %%I in ("%~dp0.") do set "PAYLOAD_ROOT=%%~fI"
set "PAYLOAD_DRIVE="
for %%I in ("!PAYLOAD_ROOT!") do set "PAYLOAD_DRIVE=%%~dI"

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
if /i not "!PAYLOAD_DRIVE!"=="!SOURCE_DRIVE!" (
    echo ERROR: payload root must be on the installer source volume.
    echo Payload drive: !PAYLOAD_DRIVE!
    echo Source drive: !SOURCE_DRIVE!
    exit /b 36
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
set "PAYLOAD_MANIFEST=!PAYLOAD_ROOT!\payload.sha256"
set "PAYLOAD_TARGET=!WINDOWS_DRIVE!\J313-Reinstall"
set "USB_LOG_DIR=!SOURCE_DRIVE!\J313-Reinstall-Logs"

if /i "%~1"=="--resume-config" goto :resume_config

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

echo.
echo PHASE: validate all reinstall payload sources
call :verify_sha256 "!PAYLOAD_ROOT!\hashfile-arm64.exe" "217253074b6a1e6987f29d57a911b82737cb6247500b3f483c1f4b96893f3ed3"
if errorlevel 1 (
    echo ERROR: bundled ARM64 SHA-256 tool is absent, corrupt, or failed its self-test.
    exit /b 37
)
call :verify_payload_manifest
if errorlevel 1 (
    echo ERROR: first-boot payload manifest or a governed source file is invalid.
    exit /b 38
)
call :verify_offline_configuration_sources
if errorlevel 1 (
    echo ERROR: unattended configuration source identity is invalid.
    exit /b 39
)
echo Payload source validation: PASS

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
    call :copy_evidence_file "!WINDOWS_DRIVE!\Windows\System32\Config" "!EVIDENCE_ROOT!\Hives" "%%H"
    if errorlevel 1 goto :evidence_failed
    >>"!EVIDENCE_ROOT!\manifest.txt" echo %%H=COPIED
)
for %%H in (SYSTEM SOFTWARE DEFAULT SAM SECURITY) do (
    for %%L in (LOG1 LOG2) do (
        if exist "!WINDOWS_DRIVE!\Windows\System32\Config\%%H.%%L" (
            call :copy_evidence_file "!WINDOWS_DRIVE!\Windows\System32\Config" "!EVIDENCE_ROOT!\Hives" "%%H.%%L"
            if errorlevel 1 goto :evidence_failed
            >>"!EVIDENCE_ROOT!\manifest.txt" echo %%H.%%L=COPIED
        ) else (
            >>"!EVIDENCE_ROOT!\manifest.txt" echo %%H.%%L=ABSENT
        )
    )
)
mkdir "!EVIDENCE_ROOT!\WINESP" >nul 2>&1
if not exist "!WINESP_DRIVE!\EFI\Microsoft\Boot\BCD" goto :evidence_failed
call :copy_evidence_file "!WINESP_DRIVE!\EFI\Microsoft\Boot" "!EVIDENCE_ROOT!\WINESP" "BCD"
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
set "EVIDENCE_FILE_LIST=%TEMP%\reinstall-windows-evidence-files.txt"
set "EVIDENCE_STEP=enumerate evidence files"
echo PHASE: hash preserved evidence
del /q "!EVIDENCE_HASHES!" >nul 2>&1
rem FOR /R does not expand a delayed variable in its root argument.
rem DIR also includes hidden/system log files with /A:-D.
dir /a:-d /s /b "!EVIDENCE_ROOT!" >"!EVIDENCE_FILE_LIST!"
if errorlevel 1 goto :evidence_failed
set "EVIDENCE_HASH_FAILURE=0"
set /a EVIDENCE_HASH_COUNT=0
for /f "usebackq delims=" %%F in ("!EVIDENCE_FILE_LIST!") do (
    set "EVIDENCE_STEP=hash %%F"
    call :get_sha256 "%%F"
    if errorlevel 1 (
        set "EVIDENCE_HASH_FAILURE=1"
    ) else (
        set /a EVIDENCE_HASH_COUNT+=1
        >>"!EVIDENCE_HASHES!" echo !PAYLOAD_HASH_VALUE!  %%F
    )
)
if "!EVIDENCE_HASH_FAILURE!"=="1" goto :evidence_failed
if "!EVIDENCE_HASH_COUNT!"=="0" goto :evidence_failed
set "EVIDENCE_STEP=publish SHA256.txt"
move /y "!EVIDENCE_HASHES!" "!EVIDENCE_ROOT!\SHA256.txt" >nul
if errorlevel 1 goto :evidence_failed
del /q "!EVIDENCE_FILE_LIST!" >nul 2>&1
echo Evidence preservation and hashes: PASS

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
:configure_offline
echo PHASE: configure offline Windows locale
call :log "PHASE: configure offline Windows locale"
rem A validated drive root has no spaces. Quoting C:\ escapes the closing
rem quote in Windows argv parsing and splits the later time-zone argument.
dism /Image:!WINDOWS_DRIVE!\ /Set-InputLocale:040C:0000040C /Set-SysLocale:en-GB /Set-UserLocale:en-GB /Set-TimeZone:"Romance Standard Time" /ScratchDir:X:\Scratch /LogPath:"!DISM_LOG!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=configure offline Windows locale"
    goto :failed
)
call :log "Exit code: 0"

echo.
echo PHASE: revalidate first-boot payload
call :log "PHASE: revalidate first-boot payload"
call :verify_sha256 "!PAYLOAD_ROOT!\hashfile-arm64.exe" "217253074b6a1e6987f29d57a911b82737cb6247500b3f483c1f4b96893f3ed3"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=revalidate ARM64 SHA-256 tool"
    goto :failed
)
call :verify_payload_manifest
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=validate first-boot payload"
    goto :failed
)
call :verify_offline_configuration_sources
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=verify offline configuration source identities"
    goto :failed
)
call :log "Exit code: 0"

echo.
echo PHASE: stage offline Windows configuration
call :log "PHASE: stage offline Windows configuration"
if not exist "!PAYLOAD_ROOT!\unattend-arm64.xml" (
    set "FAIL_CODE=41"
    set "FAIL_PHASE=locate unattended answer file"
    goto :failed
)
if not exist "!PAYLOAD_ROOT!\SetupComplete.cmd" (
    set "FAIL_CODE=42"
    set "FAIL_PHASE=locate SetupComplete bridge"
    goto :failed
)
if not exist "!WINDOWS_DRIVE!\Windows\Panther\" mkdir "!WINDOWS_DRIVE!\Windows\Panther" >nul 2>&1
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create Panther directory"
    goto :failed
)
if not exist "!WINDOWS_DRIVE!\Windows\Setup\Scripts\" mkdir "!WINDOWS_DRIVE!\Windows\Setup\Scripts" >nul 2>&1
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create Setup Scripts directory"
    goto :failed
)
if not exist "!PAYLOAD_TARGET!\" mkdir "!PAYLOAD_TARGET!" >nul 2>&1
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create first-boot payload directory"
    goto :failed
)
if not exist "!PAYLOAD_TARGET!\AppleInput\" mkdir "!PAYLOAD_TARGET!\AppleInput" >nul 2>&1
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create AppleInput payload directory"
    goto :failed
)
copy /y "!PAYLOAD_ROOT!\unattend-arm64.xml" "!WINDOWS_DRIVE!\Windows\Panther\unattend.xml" >nul
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=copy unattended answer file"
    goto :failed
)
copy /y "!PAYLOAD_ROOT!\SetupComplete.cmd" "!WINDOWS_DRIVE!\Windows\Setup\Scripts\SetupComplete.cmd" >nul
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=copy SetupComplete bridge"
    goto :failed
)
copy /y "!PAYLOAD_ROOT!\configure-first-boot.ps1" "!PAYLOAD_TARGET!\configure-first-boot.ps1" >nul
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=copy first-boot PowerShell"
    goto :failed
)
copy /y "!PAYLOAD_ROOT!\air.pub" "!PAYLOAD_TARGET!\air.pub" >nul
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=copy SSH public key"
    goto :failed
)
copy /y "!PAYLOAD_MANIFEST!" "!PAYLOAD_TARGET!\payload.sha256" >nul
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=copy payload manifest"
    goto :failed
)
for %%F in (AppleInput.sys AppleInput.inf appleinput.cat AppleInputTest.cer) do (
    copy /y "!PAYLOAD_ROOT!\AppleInput\%%F" "!PAYLOAD_TARGET!\AppleInput\%%F" >nul
    if errorlevel 1 (
        set "FAIL_CODE=!ERRORLEVEL!"
        set "FAIL_PHASE=copy AppleInput payload %%F"
        goto :failed
    )
)
call :verify_sha256 "!WINDOWS_DRIVE!\Windows\Panther\unattend.xml" "!SOURCE_HASH_UNATTEND!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=verify copied unattended answer file"
    goto :failed
)
call :verify_sha256 "!WINDOWS_DRIVE!\Windows\Setup\Scripts\SetupComplete.cmd" "!SOURCE_HASH_SETUPCOMPLETE!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=verify copied SetupComplete bridge"
    goto :failed
)
call :verify_sha256 "!PAYLOAD_TARGET!\payload.sha256" "!SOURCE_HASH_MANIFEST!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=verify copied payload manifest"
    goto :failed
)
call :verify_installed_payload
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=verify staged first-boot payload"
    goto :failed
)
call :log "Exit code: 0"

echo.
echo PHASE: create Microsoft UEFI boot files
call :log "PHASE: create Microsoft UEFI boot files"
bcdboot "!WINDOWS_DRIVE!\Windows" /l en-GB /s !WINESP_DRIVE! /f UEFI /v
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

echo.
echo PHASE: enable test signing on new boot store
call :log "PHASE: enable test signing on new boot store"
bcdedit /store "!WINESP_DRIVE!\EFI\Microsoft\Boot\BCD" /set {default} testsigning on
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=enable test signing on new boot store"
    goto :failed
)
call :log "Exit code: 0"

goto :verify_artifacts

:verify_artifacts
echo.
echo PHASE: verify installed offline and boot artifacts
call :log "PHASE: verify installed offline and boot artifacts"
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
if not exist "!WINDOWS_DRIVE!\Windows\Panther\unattend.xml" (
    set "FAIL_CODE=36"
    set "FAIL_PHASE=verify unattended answer file"
    goto :failed
)
if not exist "!WINDOWS_DRIVE!\Windows\Setup\Scripts\SetupComplete.cmd" (
    set "FAIL_CODE=37"
    set "FAIL_PHASE=verify SetupComplete bridge"
    goto :failed
)
if not exist "!PAYLOAD_TARGET!\payload.sha256" (
    set "FAIL_CODE=38"
    set "FAIL_PHASE=verify payload manifest"
    goto :failed
)
call :verify_installed_payload
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=verify installed first-boot payload"
    goto :failed
)
if not exist "!USB_LOG_DIR!\" mkdir "!USB_LOG_DIR!"
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=create USB artifact log directory"
    goto :failed
)
set "FINAL_HASHES=!USB_LOG_DIR!\final-artifacts-sha256.txt"
set "FINAL_DISKPART=%TEMP%\reinstall-windows-final-inventory.txt"
>"!FINAL_DISKPART!" echo select disk !TARGET_DISK!
>>"!FINAL_DISKPART!" echo detail disk
>>"!FINAL_DISKPART!" echo list volume
diskpart /s "!FINAL_DISKPART!" >"!USB_LOG_DIR!\final-diskpart-inventory.txt" 2>&1
if errorlevel 1 (
    set "FAIL_CODE=!ERRORLEVEL!"
    set "FAIL_PHASE=write final DiskPart inventory"
    goto :failed
)
>"!FINAL_HASHES!" echo Final installed artifact SHA-256
set "FINAL_HASH_FAILURE=0"
for %%F in (
    "!WINDOWS_DRIVE!\Windows\Panther\unattend.xml"
    "!WINDOWS_DRIVE!\Windows\Setup\Scripts\SetupComplete.cmd"
    "!PAYLOAD_TARGET!\configure-first-boot.ps1"
    "!PAYLOAD_TARGET!\payload.sha256"
    "!PAYLOAD_TARGET!\air.pub"
    "!PAYLOAD_TARGET!\AppleInput\AppleInput.sys"
    "!PAYLOAD_TARGET!\AppleInput\AppleInput.inf"
    "!PAYLOAD_TARGET!\AppleInput\appleinput.cat"
    "!PAYLOAD_TARGET!\AppleInput\AppleInputTest.cer"
    "!WINDOWS_DRIVE!\Windows\System32\winload.efi"
    "!WINESP_DRIVE!\EFI\Microsoft\Boot\BCD"
    "!WINESP_DRIVE!\EFI\BOOT\BOOTAA64.EFI"
) do (
    call :get_sha256 "%%~fF"
    if errorlevel 1 (
        set "FINAL_HASH_FAILURE=1"
    ) else (
        >>"!FINAL_HASHES!" echo !PAYLOAD_HASH_VALUE!  %%~fF
    )
)
del /q "!FINAL_DISKPART!" >nul 2>&1
if "!FINAL_HASH_FAILURE!"=="1" (
    set "FAIL_CODE=39"
    set "FAIL_PHASE=write final artifact hashes"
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

:resume_config
rem EXP343: resume only the hash-pinned successful image application.
rem Disk identity checks above still run. This branch never reaches format/apply.
echo RESUME CONFIGURATION ONLY - NO FORMAT OR IMAGE APPLICATION
call :verify_sha256 "!PAYLOAD_ROOT!\hashfile-arm64.exe" "217253074b6a1e6987f29d57a911b82737cb6247500b3f483c1f4b96893f3ed3"
if errorlevel 1 exit /b 61
call :verify_sha256 "!PAYLOAD_ROOT!\resume-apply.log" "e3fa6bd83d2aaf0623125234e0ff5f4ad0d8474bd038c4efbe674571230a321a"
if errorlevel 1 (
    echo ERROR: successful apply receipt is absent or different. No resume.
    exit /b 62
)
set "RESUME_WINDOWS_MATCH=0"
set "RESUME_ESP_MATCH=0"
for /f "usebackq delims=" %%L in ("!PAYLOAD_ROOT!\resume-apply.log") do (
    if "%%L"=="Windows target: !WINDOWS_DRIVE!" set "RESUME_WINDOWS_MATCH=1"
    if "%%L"=="WINESP target: !WINESP_DRIVE!" set "RESUME_ESP_MATCH=1"
)
if not "!RESUME_WINDOWS_MATCH!!RESUME_ESP_MATCH!"=="11" (
    echo ERROR: current target letters differ from the accepted apply receipt.
    exit /b 63
)
call :verify_sha256 "!WINDOWS_DRIVE!\Windows\System32\winload.efi" "cce44a3beddbfb9a0b980522ab6b442d99507b1880e020ad637306921dbb5c7e"
if errorlevel 1 (
    echo ERROR: applied Windows loader does not match the exact ARM64 image.
    exit /b 64
)
call :verify_payload_manifest
if errorlevel 1 exit /b 65
call :verify_offline_configuration_sources
if errorlevel 1 exit /b 66
set "IMAGE_INDEX=3"
set "LOG_FILE=!SOURCE_DRIVE!\windows-resume.log"
set "DISM_LOG=!SOURCE_DRIVE!\windows-resume-dism.log"
set "OS_DISKPART=%TEMP%\reinstall-windows-os.txt"
set "ESP_DISKPART=%TEMP%\reinstall-windows-esp.txt"
if not exist "X:\Scratch\" mkdir "X:\Scratch"
if not exist "X:\Scratch\" exit /b 67
call :log "RESUME: EXP343 successful apply receipt and exact image verified"
call :log "Windows target: !WINDOWS_DRIVE!"
call :log "WINESP target: !WINESP_DRIVE!"
goto :configure_offline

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
if defined EVIDENCE_STEP echo Step: !EVIDENCE_STEP!
if defined EVIDENCE_COPY_SOURCE echo Last file: !EVIDENCE_COPY_SOURCE!
if exist "!EVIDENCE_ROOT!\copy.log" echo Copy details: !EVIDENCE_ROOT!\copy.log
exit /b 33

:copy_evidence_file
rem Preserve empty/hidden/system transaction logs without changing the source.
rem Robocopy return values below 8 are non-fatal; byte comparison is mandatory.
set "EVIDENCE_COPY_SOURCE=%~1\%~3"
set "EVIDENCE_STEP=copy and verify %~3"
echo Preserving %~3...
for %%F in ("%~1\%~3") do >>"!EVIDENCE_ROOT!\manifest.txt" echo SOURCE=%%~fF size=%%~zF attributes=%%~aF
robocopy "%~1" "%~2" "%~3" /COPY:DAT /R:1 /W:1 /NP >>"!EVIDENCE_ROOT!\copy.log" 2>&1
if errorlevel 8 exit /b 1
call :get_sha256 "%~1\%~3"
if errorlevel 1 exit /b 1
set "EVIDENCE_SOURCE_HASH=!PAYLOAD_HASH_VALUE!"
call :verify_sha256 "%~2\%~3" "!EVIDENCE_SOURCE_HASH!"
exit /b !ERRORLEVEL!

:copy_optional_directory
set "EVIDENCE_STEP=preserve %~3"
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

:verify_payload_manifest
set "PAYLOAD_HASH_CONFIGURE="
set "PAYLOAD_HASH_AIR="
set "PAYLOAD_HASH_APPLEINPUT_SYS="
set "PAYLOAD_HASH_APPLEINPUT_INF="
set "PAYLOAD_HASH_APPLEINPUT_CAT="
set "PAYLOAD_HASH_APPLEINPUT_CER="
set "PAYLOAD_MANIFEST_SEEN_CONFIGURE="
set "PAYLOAD_MANIFEST_SEEN_AIR="
set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_SYS="
set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_INF="
set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_CAT="
set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_CER="
set /a PAYLOAD_MANIFEST_COUNT=0
if not exist "!PAYLOAD_MANIFEST!" exit /b 1
for /f "usebackq eol=| tokens=1,2,*" %%A in ("!PAYLOAD_MANIFEST!") do (
    set /a PAYLOAD_MANIFEST_COUNT+=1
    set "PAYLOAD_MANIFEST_HASH=%%A"
    set "PAYLOAD_MANIFEST_PATH=%%B"
    set "PAYLOAD_MANIFEST_EXTRA=%%C"
    if defined PAYLOAD_MANIFEST_EXTRA exit /b 1
    if "!PAYLOAD_MANIFEST_PATH:~0,1!"=="*" set "PAYLOAD_MANIFEST_PATH=!PAYLOAD_MANIFEST_PATH:~1!"
    call :validate_sha256_value "!PAYLOAD_MANIFEST_HASH!"
    if errorlevel 1 exit /b 1
    if /i "!PAYLOAD_MANIFEST_PATH!"=="configure-first-boot.ps1" (
        if defined PAYLOAD_MANIFEST_SEEN_CONFIGURE exit /b 1
        set "PAYLOAD_MANIFEST_SEEN_CONFIGURE=1"
        set "PAYLOAD_HASH_CONFIGURE=!PAYLOAD_MANIFEST_HASH!"
    )
    if /i "!PAYLOAD_MANIFEST_PATH!"=="air.pub" (
        if defined PAYLOAD_MANIFEST_SEEN_AIR exit /b 1
        set "PAYLOAD_MANIFEST_SEEN_AIR=1"
        set "PAYLOAD_HASH_AIR=!PAYLOAD_MANIFEST_HASH!"
    )
    if /i "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\AppleInput.sys" (
        if defined PAYLOAD_MANIFEST_SEEN_APPLEINPUT_SYS exit /b 1
        set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_SYS=1"
        set "PAYLOAD_HASH_APPLEINPUT_SYS=!PAYLOAD_MANIFEST_HASH!"
    )
    if /i "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\AppleInput.inf" (
        if defined PAYLOAD_MANIFEST_SEEN_APPLEINPUT_INF exit /b 1
        set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_INF=1"
        set "PAYLOAD_HASH_APPLEINPUT_INF=!PAYLOAD_MANIFEST_HASH!"
    )
    if /i "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\appleinput.cat" (
        if defined PAYLOAD_MANIFEST_SEEN_APPLEINPUT_CAT exit /b 1
        set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_CAT=1"
        set "PAYLOAD_HASH_APPLEINPUT_CAT=!PAYLOAD_MANIFEST_HASH!"
    )
    if /i "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\AppleInputTest.cer" (
        if defined PAYLOAD_MANIFEST_SEEN_APPLEINPUT_CER exit /b 1
        set "PAYLOAD_MANIFEST_SEEN_APPLEINPUT_CER=1"
        set "PAYLOAD_HASH_APPLEINPUT_CER=!PAYLOAD_MANIFEST_HASH!"
    )
    if /i not "!PAYLOAD_MANIFEST_PATH!"=="configure-first-boot.ps1" if /i not "!PAYLOAD_MANIFEST_PATH!"=="air.pub" if /i not "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\AppleInput.sys" if /i not "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\AppleInput.inf" if /i not "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\appleinput.cat" if /i not "!PAYLOAD_MANIFEST_PATH!"=="AppleInput\AppleInputTest.cer" exit /b 1
)
if not "!PAYLOAD_MANIFEST_COUNT!"=="6" exit /b 1
if not defined PAYLOAD_HASH_CONFIGURE exit /b 1
if not defined PAYLOAD_HASH_AIR exit /b 1
if not defined PAYLOAD_HASH_APPLEINPUT_SYS exit /b 1
if not defined PAYLOAD_HASH_APPLEINPUT_INF exit /b 1
if not defined PAYLOAD_HASH_APPLEINPUT_CAT exit /b 1
if not defined PAYLOAD_HASH_APPLEINPUT_CER exit /b 1
if /i not "!PAYLOAD_HASH_CONFIGURE!"=="e6e4fc7b89b885f9a3065cb544945f223fabcc87e0a5c2e1c4ead88b14a92f72" exit /b 1
if /i not "!PAYLOAD_HASH_AIR!"=="44cd215090d342a00b4d6e3338e50c263bc697f6c20437ec8139192549ae38d0" exit /b 1
if /i not "!PAYLOAD_HASH_APPLEINPUT_SYS!"=="15fbb42e0b7a686282c7874495fb1ac0214096a81a20e879b1a2690c9c19c1ef" exit /b 1
if /i not "!PAYLOAD_HASH_APPLEINPUT_INF!"=="6d57e67faa703e0698027c587d7761bb0b3287fbc96575daeb6573159fec0a23" exit /b 1
if /i not "!PAYLOAD_HASH_APPLEINPUT_CAT!"=="325875ac2aacabfbb2ab008dcb31149bb7e9c7361143e7d16e31bac61cd8bd07" exit /b 1
if /i not "!PAYLOAD_HASH_APPLEINPUT_CER!"=="fea6b5b61a715ec47317abcfb77988d56023a218e7a373b8347237449d1269ed" exit /b 1
call :verify_sha256 "!PAYLOAD_ROOT!\configure-first-boot.ps1" "!PAYLOAD_HASH_CONFIGURE!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_ROOT!\air.pub" "!PAYLOAD_HASH_AIR!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_ROOT!\AppleInput\AppleInput.sys" "!PAYLOAD_HASH_APPLEINPUT_SYS!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_ROOT!\AppleInput\AppleInput.inf" "!PAYLOAD_HASH_APPLEINPUT_INF!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_ROOT!\AppleInput\appleinput.cat" "!PAYLOAD_HASH_APPLEINPUT_CAT!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_ROOT!\AppleInput\AppleInputTest.cer" "!PAYLOAD_HASH_APPLEINPUT_CER!"
exit /b !ERRORLEVEL!

:verify_offline_configuration_sources
call :verify_sha256 "!PAYLOAD_ROOT!\unattend-arm64.xml" "803d17ad667fcf8bad646351becc404aeb0f66572e6c7601d26807d5e54c3432"
if errorlevel 1 exit /b 1
set "SOURCE_HASH_UNATTEND=!PAYLOAD_HASH_VALUE!"
call :verify_sha256 "!PAYLOAD_ROOT!\SetupComplete.cmd" "57c90faf168cb9b40bd6cb8c754b213cf9a16472d0e5f5ad2e97fff7748d19cd"
if errorlevel 1 exit /b 1
set "SOURCE_HASH_SETUPCOMPLETE=!PAYLOAD_HASH_VALUE!"
call :get_sha256 "!PAYLOAD_MANIFEST!"
if errorlevel 1 exit /b 1
set "SOURCE_HASH_MANIFEST=!PAYLOAD_HASH_VALUE!"
exit /b 0

:verify_installed_payload
call :verify_sha256 "!PAYLOAD_TARGET!\configure-first-boot.ps1" "!PAYLOAD_HASH_CONFIGURE!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_TARGET!\air.pub" "!PAYLOAD_HASH_AIR!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_TARGET!\AppleInput\AppleInput.sys" "!PAYLOAD_HASH_APPLEINPUT_SYS!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_TARGET!\AppleInput\AppleInput.inf" "!PAYLOAD_HASH_APPLEINPUT_INF!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_TARGET!\AppleInput\appleinput.cat" "!PAYLOAD_HASH_APPLEINPUT_CAT!"
if errorlevel 1 exit /b 1
call :verify_sha256 "!PAYLOAD_TARGET!\AppleInput\AppleInputTest.cer" "!PAYLOAD_HASH_APPLEINPUT_CER!"
exit /b !ERRORLEVEL!

:validate_sha256_value
set "PAYLOAD_HASH_VALUE=%~1"
if "!PAYLOAD_HASH_VALUE:~63,1!"=="" exit /b 1
if not "!PAYLOAD_HASH_VALUE:~64,1!"=="" exit /b 1
set "PAYLOAD_HASH_INVALID="
for /f "delims=0123456789abcdefABCDEF" %%A in ("!PAYLOAD_HASH_VALUE!") do set "PAYLOAD_HASH_INVALID=%%A"
if defined PAYLOAD_HASH_INVALID exit /b 1
exit /b 0

:verify_sha256
call :get_sha256 "%~1"
if errorlevel 1 exit /b 1
if /i not "!PAYLOAD_HASH_VALUE!"=="%~2" exit /b 1
exit /b 0

:get_sha256
if not exist "%~1" exit /b 1
if not exist "!PAYLOAD_ROOT!\hashfile-arm64.exe" exit /b 1
set "PAYLOAD_HASH_VALUE="
set "PAYLOAD_HASH_OUTPUT=%TEMP%\reinstall-windows-payload-sha256.txt"
set "PAYLOAD_HASH_INPUT=%TEMP%\reinstall-windows-payload-path.txt"
del /q "!PAYLOAD_HASH_OUTPUT!" >nul 2>&1
del /q "!PAYLOAD_HASH_INPUT!" >nul 2>&1
>"!PAYLOAD_HASH_INPUT!" <nul set /p "=%~1"
"!PAYLOAD_ROOT!\hashfile-arm64.exe" <"!PAYLOAD_HASH_INPUT!" >"!PAYLOAD_HASH_OUTPUT!" 2>&1
if errorlevel 1 (
    del /q "!PAYLOAD_HASH_INPUT!" "!PAYLOAD_HASH_OUTPUT!" >nul 2>&1
    exit /b 1
)
for /f "usebackq tokens=1" %%A in ("!PAYLOAD_HASH_OUTPUT!") do if not defined PAYLOAD_HASH_VALUE set "PAYLOAD_HASH_VALUE=%%A"
del /q "!PAYLOAD_HASH_INPUT!" "!PAYLOAD_HASH_OUTPUT!" >nul 2>&1
call :validate_sha256_value "!PAYLOAD_HASH_VALUE!"
exit /b !ERRORLEVEL!

:log
>>"!LOG_FILE!" echo %~1
exit /b 0
