# repackage-driver.ps1 refuses OpenGL files in the wrong place before it writes
# anything. Needs the four built files; no KMD, no signature. Prints
# REPACKAGE_OPENGL_PASS.
param([Parameter(Mandatory=$true)][string]$X64, [Parameter(Mandatory=$true)][string]$Arm64, [Parameter(Mandatory=$true)][string]$Forwarder,
      [Parameter(Mandatory=$true)][string]$X86)
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot 'repackage-driver.ps1'
$dir = Join-Path ([IO.Path]::GetTempPath()) ('agx-repack-' + [guid]::NewGuid().ToString('N'))
$out = Join-Path $dir 'package'
New-Item -ItemType Directory $out | Out-Null
Set-Content (Join-Path $out 'kept.txt') 'kept'
# An ARM64 DLL that is no OpenGL driver
$foreign = Join-Path $dir 'foreign.dll'
$bytes = [IO.File]::ReadAllBytes((Join-Path $env:windir 'System32\version.dll'))
[BitConverter]::GetBytes([uint16]0xaa64).CopyTo($bytes, [BitConverter]::ToInt32($bytes, 0x3c) + 4)
[IO.File]::WriteAllBytes($foreign, $bytes)
$cases = @(
    @('right files', $X64, $Arm64, $Forwarder, '*AppleAgxRenderAdmission.sys*'),   # passes the check, then finds no KMD
    @('swapped ARM64 and forwarder', $X64, $Forwarder, $Arm64, 'wrong OpenGL file: -OpenGLArm64Icd*'),
    @('forwarder twice', $X64, $Forwarder, $Forwarder, 'wrong OpenGL file: -OpenGLArm64Icd*'),
    @('ARM64 twice', $X64, $Arm64, $Arm64, 'wrong OpenGL file: -OpenGLForwarder*'),
    @('swapped x64 and ARM64', $Arm64, $X64, $Forwarder, 'wrong PE machine: -OpenGL64Icd*'),
    @('no OpenGL driver', $X64, $foreign, $Forwarder, 'no OpenGL driver: -OpenGLArm64Icd*'),
    @('x64 file absent', '', $Arm64, $Forwarder, 'pass -OpenGLArm64Icd and -OpenGLForwarder together*'),
    @('x64 file as the x86 ICD', $X64, $Arm64, $Forwarder, 'wrong PE machine: -WowOpenGLIcd*', $X64))
try {
    foreach ($case in $cases) {
        $message = 'accepted'
        $wow = if ($case.Count -gt 5) { $case[5] } else { $X86 }
        try {
            & $script -BinaryDirectory (Join-Path $dir 'none') -Inf 'none' -Out $out -SignerThumbprint 'none' -WowOpenGLIcd $wow `
                -OpenGL64Icd $case[1] -OpenGLArm64Icd $case[2] -OpenGLForwarder $case[3] | Out-Null
        } catch { $message = $_.Exception.Message }
        if ($message -notlike $case[4]) { throw "REPACKAGE_OPENGL_FAIL $($case[0]): $message" }
        if (!(Test-Path (Join-Path $out 'kept.txt'))) { throw "REPACKAGE_OPENGL_FAIL $($case[0]): the output was touched" }
    }
    "REPACKAGE_OPENGL_PASS $($cases.Count) cases"
} finally { Remove-Item -LiteralPath $dir -Recurse -Force }
