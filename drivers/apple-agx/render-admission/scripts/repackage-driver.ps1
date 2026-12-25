# Re-catalog an already built, signed render-admission package with a new INF
# (and the x86 OpenGL ICD and x86 D3D UMD) without rebuilding the binaries.
#
# EXP1156-EXP1159: dxgkrnl fails DpiAddDevice with STATUS_DEVICE_CONFIGURATION_ERROR
# (Code 31) when the INF DriverVer differs from the KMD VERSIONINFO
# (CHG-20260904-461/462). The DriverVer is therefore taken from the KMD
# binary, never from the caller, and verify-package-version.ps1 gates the
# result exactly as build-driver.ps1 does.
param(
    [Parameter(Mandatory = $true)][string]$BinaryDirectory,
    [Parameter(Mandatory = $true)][string]$Inf,
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$WowOpenGLIcd,
    # The x64 OpenGL ICD (build-icd64-from-source.ps1) for 64-bit programs, copied as the
    # AppleAgxOpenGL64.dll the INF's OpenGLDriverName already names. Without it
    # the file stays absent and 64-bit programs keep Microsoft's GDI Generic.
    [string]$OpenGL64Icd,
    # The ARM64 ICD for native programs and the ARM64X forwarder of
    # windows\icd\forwarder: the forwarder takes the name AppleAgxOpenGL64.dll
    # and the two ICDs go to System32, where a forwarded export finds them (as
    # the UMD's below). Pass both, with -OpenGL64Icd, or neither.
    [string]$OpenGLArm64Icd,
    [string]$OpenGLForwarder,
    # EXP1222: the WOW64 D3D UMD (build-umd-x86.ps1), UserModeDriverNameWow.
    [string]$WowUmd,
    # EXP1820: x64 processes on ARM64 Windows load the same System32 UMD name
    # (EXP1800). An ARM64X forwarder under that name sends native callers to
    # AppleAgxRenderAdmissionUmdArm64.dll and x64 callers to
    # AppleAgxRenderAdmissionUmdX64.dll (EXP1805); pass both or neither.
    [string]$X64Umd,
    [string]$Arm64xForwarder,
    # The package that ships: the WOW64 UMD must carry the DriverVer too.
    [switch]$RequireWowVersion,
    [Parameter(Mandatory = $true)][string]$SignerThumbprint,
    [string]$Kit = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0',
    [string]$SignTool = ''
)
$builderRoot = if ($env:APPLE_AGX_BUILDER_ROOT) { $env:APPLE_AGX_BUILDER_ROOT } else { 'C:\Users\pauls\APB12E~1\active' }  # builder root: APPLE AGX\active (8.3 alias, no space)
if (!$SignTool) { $SignTool = "$builderRoot\packages\Microsoft.Windows.SDK.CPP.10.0.28000.2526\c\bin\10.0.28000.0\x86\signtool.exe" }
$ErrorActionPreference = 'Stop'
$sys = Join-Path $BinaryDirectory 'AppleAgxRenderAdmission.sys'
$umd = Join-Path $BinaryDirectory 'AppleAgxRenderAdmissionUmd.dll'
$info = [Diagnostics.FileVersionInfo]::GetVersionInfo($sys)
if ([string]::IsNullOrWhiteSpace($info.FileVersion)) { throw 'KMD has no VERSIONINFO' }
$version = '{0}.{1}.{2}.{3}' -f $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart
New-Item -ItemType Directory -Force $Out | Out-Null
Get-ChildItem $Out -File | Remove-Item -Force
if ($X64Umd -or $Arm64xForwarder) {
    if (-not ($X64Umd -and $Arm64xForwarder)) { throw 'pass both -X64Umd and -Arm64xForwarder' }
    Copy-Item $sys $Out
    Copy-Item $umd (Join-Path $Out 'AppleAgxRenderAdmissionUmdArm64.dll')
    Copy-Item $Arm64xForwarder (Join-Path $Out 'AppleAgxRenderAdmissionUmd.dll')
    Copy-Item $X64Umd (Join-Path $Out 'AppleAgxRenderAdmissionUmdX64.dll')
} else {
    Copy-Item $sys, $umd $Out
}
Copy-Item $Inf (Join-Path $Out 'AppleAgxRenderAdmission.inf')
if ($WowOpenGLIcd) { Copy-Item $WowOpenGLIcd (Join-Path $Out 'AppleAgxOpenGL32.dll') }
if ([bool]$OpenGLArm64Icd -ne [bool]$OpenGLForwarder -or ($OpenGLForwarder -and -not $OpenGL64Icd)) {
    throw 'pass -OpenGLArm64Icd and -OpenGLForwarder together, with -OpenGL64Icd'
}
if ($OpenGL64Icd) {
    # The PE machine: IMAGE_FILE_MACHINE_AMD64, IMAGE_FILE_MACHINE_ARM64 (an ARM64X image is marked ARM64).
    foreach ($check in @(@($OpenGL64Icd, 0x8664), @($OpenGLArm64Icd, 0xaa64), @($OpenGLForwarder, 0xaa64))) {
        if (!$check[0]) { continue }
        $icd = [IO.File]::ReadAllBytes($check[0])
        if ([BitConverter]::ToUInt16($icd, [BitConverter]::ToInt32($icd, 0x3c) + 4) -ne $check[1]) {
            throw "wrong PE machine: $($check[0])"
        }
    }
    if ($OpenGLForwarder) {
        Copy-Item $OpenGLForwarder (Join-Path $Out 'AppleAgxOpenGL64.dll')
        Copy-Item $OpenGL64Icd (Join-Path $Out 'AppleAgxOpenGLX64.dll')
        Copy-Item $OpenGLArm64Icd (Join-Path $Out 'AppleAgxOpenGLArm64.dll')
    } else {
        Copy-Item $OpenGL64Icd (Join-Path $Out 'AppleAgxOpenGL64.dll')
    }
    # The copy list and the source disk entry follow the WOW64 ICD's.
    $staged = Join-Path $Out 'AppleAgxRenderAdmission.inf'
    $text = [IO.File]::ReadAllText($staged)
    foreach ($suffix in @('', '=1')) {
        $line = [regex]"(?m)^AppleAgxOpenGL32\.dll$suffix(?=\r?$)"
        if ($line.Matches($text).Count -ne 1) { throw "INF anchor: AppleAgxOpenGL32.dll$suffix" }
        $text = $line.Replace($text, "AppleAgxOpenGL32.dll$suffix`r`nAppleAgxOpenGL64.dll$suffix")
    }
    if ($OpenGLForwarder) {
        foreach ($pair in @(@('AppleAgxRenderAdmissionUmd\.dll,,,0x4000', 'AppleAgxOpenGL{0}.dll,,,0x4000'),
                            @('AppleAgxRenderAdmissionUmd\.dll=1', 'AppleAgxOpenGL{0}.dll=1'))) {
            $line = [regex]"(?m)^$($pair[0])(?=\r?$)"
            if ($line.Matches($text).Count -ne 1) { throw "INF anchor: $($pair[0])" }
            $added = ($line.Match($text).Value, ($pair[1] -f 'Arm64'), ($pair[1] -f 'X64')) -join "`r`n"
            $text = $line.Replace($text, $added)
        }
    }
    [IO.File]::WriteAllText($staged, $text, [Text.Encoding]::ASCII)
}
if ($WowUmd) { Copy-Item $WowUmd (Join-Path $Out 'AppleAgxRenderAdmissionUmd32.dll') }
# Native tools report through stderr and exit codes; judge the exit codes.
$ErrorActionPreference = 'Continue'
& "$Kit\x64\stampinf.exe" -d '*' -a 'ARM64' -v $version -k '1.15' -x -f (Join-Path $Out 'AppleAgxRenderAdmission.inf')
if ($LASTEXITCODE) { throw "stampinf failed $LASTEXITCODE" }
& "$Kit\x86\inf2cat.exe" /os:Server10_arm64 /USELOCALTIME "/driver:$Out\"
if ($LASTEXITCODE) { throw "Inf2Cat failed $LASTEXITCODE" }
& $SignTool sign /ph /fd sha256 /sha1 $SignerThumbprint (Join-Path $Out 'appleagxrenderadmission.cat')
if ($LASTEXITCODE) { throw "signtool failed $LASTEXITCODE" }
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'verify-package-version.ps1') -PackageDirectory $Out -RequireWowVersion:$RequireWowVersion
