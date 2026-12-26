param([Parameter(Mandatory=$true)][string]$PackageDirectory)
$ErrorActionPreference = 'Stop'
$verify = Join-Path $PSScriptRoot 'verify-package-version.ps1'
& $verify -PackageDirectory $PackageDirectory
$testDir = Join-Path ([IO.Path]::GetTempPath()) ('AppleAgxVersionTest-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $testDir | Out-Null
try {
    Get-ChildItem -LiteralPath $PackageDirectory -File | Where-Object Extension -in '.inf', '.sys', '.dll' |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName $testDir }
    $inf = Join-Path $testDir 'AppleAgxRenderAdmission.inf'
    $original = Get-Content -Raw $inf
    $wrong = [regex]::Replace($original, '(?im)^(DriverVer\s*=\s*[^,\r\n]+,)\s*[^\r\n]+', '${1}1.2.3.4')
    Set-Content -LiteralPath $inf -Value $wrong
    $rejected = $false
    try { & $verify -PackageDirectory $testDir } catch {
        if ($_.Exception.Message -notlike 'Package version mismatch:*') { throw }
        $rejected = $true
    }
    if (-not $rejected) { throw 'Verifier accepted mismatched INF' }
    Set-Content -LiteralPath $inf -Value $original
    Remove-Item -LiteralPath (Join-Path $testDir 'AppleAgxRenderAdmission.sys')
    $rejected = $false
    try { & $verify -PackageDirectory $testDir } catch {
        if ($_.Exception.Message -notlike 'Missing package binary:*') { throw }
        $rejected = $true
    }
    if (-not $rejected) { throw 'Verifier accepted missing KMD' }
    Copy-Item (Join-Path $PackageDirectory 'AppleAgxRenderAdmission.sys') $testDir
    # A file that the INF does not copy never reaches the guest; one that it
    # copies must be there. Every file of the package in turn.
    Copy-Item (Join-Path $PackageDirectory 'AppleAgxRenderAdmissionUmd.dll') (Join-Path $testDir 'Foreign.dll')
    $cases = @(@{ Name = 'Foreign.dll'; Message = 'Package binary that the INF does not copy: Foreign.dll' })
    foreach ($file in @(Get-ChildItem -LiteralPath $PackageDirectory -File | Where-Object Extension -in '.sys', '.dll')) {
        $cases += @{ Name = $file.Name; Message = "Missing package binary: $($file.Name)" }
    }
    foreach ($case in $cases) {
        $rejected = $false
        if ($case.Name -ne 'Foreign.dll') { Remove-Item -LiteralPath (Join-Path $testDir $case.Name) }
        try { & $verify -PackageDirectory $testDir | Out-Null } catch {
            if ($_.Exception.Message -ne $case.Message) { throw }
            $rejected = $true
        }
        if (-not $rejected) { throw "Verifier accepted: $($case.Message)" }
        if ($case.Name -eq 'Foreign.dll') { Remove-Item -LiteralPath (Join-Path $testDir $case.Name) }
        else { Copy-Item (Join-Path $PackageDirectory $case.Name) $testDir }
    }
    Write-Output "Package version tests PASS: matching artifact / mismatched INF / missing KMD / $($cases.Count) file cases"
} finally {
    Remove-Item -LiteralPath $testDir -Recurse -Force
}
