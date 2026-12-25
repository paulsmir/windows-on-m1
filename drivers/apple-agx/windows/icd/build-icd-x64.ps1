# The OpenGL ICD of 64-bit (x64) programs, packaged as AppleAgxOpenGL64.dll
# (repackage-driver.ps1 -OpenGL64Icd): the sources, frontend and winsys of the
# x86 ICD, linked for x64 against configure-x64-gl-nir.ps1's Mesa build and an
# x64 Asahi runtime closure.
param(
  [Parameter(Mandatory = $true)][string]$Repository,
  [Parameter(Mandatory = $true)][string]$Closure,
  [Parameter(Mandatory = $true)][string]$Out,
  [string]$MesaBuild = ''
)
& (Join-Path $PSScriptRoot 'build-icd-x86.ps1') -Repository $Repository -Closure $Closure -Out $Out -MesaBuild $MesaBuild -Architecture x64
