# The gate of a finished package: every file the INF copies is there, once in
# SourceDisksFiles, and carries the DriverVer. Files that only another version
# or no version can be had for: the x86 OpenGL ICD has no VERSIONINFO; the WOW64
# UMD of the build stage is a placeholder (-RequireWowVersion refuses it: pass
# it for the package that ships).
param([Parameter(Mandatory=$true)][string]$PackageDirectory, [switch]$RequireWowVersion)
$ErrorActionPreference = 'Stop'
function Get-InfCopiedFile([string]$Text) {
    # The files that the INF's CopyFiles sections install, with the DirID of
    # their section. The same text stands in verify-package-version.ps1 and
    # agx-remove-experiment-driver.ps1 (the guest gets that one alone).
    $section = ''; $dirs = @{}; $files = @{}; $wanted = @()
    foreach ($raw in ($Text -split '\r?\n')) {
        $line = ($raw -replace ';.*$', '').Trim()
        if (!$line) { continue }
        if ($line -match '^\[(.+)\]$') { $section = $Matches[1].Trim(); continue }
        if ($section -eq 'DestinationDirs') {
            $name, $value = $line -split '=', 2
            $dirs[$name.Trim()] = ($value -replace '\s', '')
        } elseif ($line -match '^CopyFiles\s*=\s*(.+)$') {
            $wanted += @($Matches[1] -split ',' | ForEach-Object { $_.Trim() })
        } else {
            if (!$files.ContainsKey($section)) { $files[$section] = @() }
            $files[$section] += ($line -split ',')[0].Trim()
        }
    }
    if (!$wanted.Count) { throw 'INF without CopyFiles' }
    foreach ($name in $wanted) {
        if (!$dirs.ContainsKey($name) -or !$files.ContainsKey($name)) { throw "INF CopyFiles section incomplete: $name" }
        if (@('11', '13', '10,SysWOW64') -notcontains $dirs[$name]) { throw "INF destination not known: $name=$($dirs[$name])" }
        foreach ($file in $files[$name]) {
            if ($file -notmatch '^[A-Za-z0-9_.-]+$') { throw "INF file name not known: $file" }
            [pscustomobject]@{ Name = $file; Directory = $dirs[$name] }
        }
    }
}
$inf = Join-Path $PackageDirectory 'AppleAgxRenderAdmission.inf'
$text = Get-Content -Raw $inf
$match = [regex]::Match($text, '(?im)^DriverVer\s*=\s*[^,\r\n]+,\s*(\d+\.\d+\.\d+\.\d+)\s*$')
if (-not $match.Success) { throw 'Missing numeric INF DriverVer' }
$expected = [version]$match.Groups[1].Value
$copied = @(Get-InfCopiedFile $text)
if (@($copied | Group-Object Name | Where-Object Count -ne 1).Count) { throw 'INF copies a file twice' }
foreach ($file in $copied) {
    $name = $file.Name
    if ([regex]::Matches($text, "(?im)^$([regex]::Escape($name))\s*=\s*1\s*$").Count -ne 1) { throw "INF source disk entry: $name" }
    $path = Join-Path $PackageDirectory $name
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing package binary: $name" }
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
    if ([string]::IsNullOrWhiteSpace($info.FileVersion)) {
        if ($name -eq 'AppleAgxOpenGL32.dll') { continue }
        throw "Missing VERSIONINFO: $name"
    }
    $actual = [version]::new($info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart)
    if ($actual -eq $expected) { continue }
    if ($file.Directory -eq '10,SysWOW64' -and -not $RequireWowVersion) {
        Write-Output "WOW64 file of another version: $name=$actual"
        continue
    }
    throw "Package version mismatch: $name=$actual INF=$expected"
}
foreach ($binary in @(Get-ChildItem -LiteralPath $PackageDirectory -File | Where-Object Extension -in '.dll', '.sys')) {
    if (@($copied | Where-Object Name -eq $binary.Name).Count -ne 1) { throw "Package binary that the INF does not copy: $($binary.Name)" }
}
Write-Output "Package versions coherent: $expected"
