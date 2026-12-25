# The removal of a DLL that a running program holds (agx-remove-experiment-driver.ps1),
# on any Windows, in a new folder: no driver, no registry change. A child process
# loads a copy of a system DLL. Prints LEFT_FILES_PASS.
$ErrorActionPreference = 'Stop'
$source = Join-Path $PSScriptRoot 'agx-remove-experiment-driver.ps1'
$ast = [Management.Automation.Language.Parser]::ParseFile($source, [ref]$null, [ref]$null)
foreach ($name in 'Request-DeleteAtRestart', 'Remove-InstalledFile', 'Read-LeftFile', 'Write-LeftFile', 'Clear-LeftFile') {
    $function = @($ast.FindAll({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true))
    if ($function.Count -ne 1) { throw "function absent: $name" }
    . ([scriptblock]::Create($function[0].Extent.Text))
}
$script:checks = 0
function Check([bool]$Good, [string]$What) { if (!$Good) { throw "LEFT_FILES_FAIL $What" }; ++$script:checks }
$dir = Join-Path ([IO.Path]::GetTempPath()) ('agx-left-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $dir | Out-Null
$LeftFiles = Join-Path $dir 'state\files-left.json'
$dll = Join-Path $dir 'AppleAgxHeld.dll'
$other = Join-Path $dir 'AppleAgxOther.dll'
$child = $null
try {
    # The real call, without the flag that registers a file: Windows registers
    # even a file that does not exist.
    Check (!(Request-DeleteAtRestart (Join-Path $dir 'absent.dll') 0)) 'MoveFileEx can be called'
    $script:asked = @()
    function Request-DeleteAtRestart([string]$Path) { $script:asked += $Path; return $true }

    Copy-Item (Join-Path $env:windir 'System32\version.dll') $dll
    Set-Content $other 'free'
    $hold = "Add-Type -Namespace T -Name L -MemberDefinition '[DllImport(`"kernel32.dll`", CharSet=CharSet.Unicode)] public static extern IntPtr LoadLibrary(string n);'; " +
            "if ([T.L]::LoadLibrary('$dll') -eq [IntPtr]::Zero) { exit 1 }; Set-Content '$dir\ready' 1; Start-Sleep 120"
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($hold))
    $child = Start-Process powershell.exe -ArgumentList '-NoProfile', '-EncodedCommand', $encoded -PassThru -WindowStyle Hidden
    for ($i = 0; $i -lt 240 -and !(Test-Path "$dir\ready"); ++$i) { Start-Sleep -Milliseconds 250 }
    Check (Test-Path "$dir\ready") 'the child holds the DLL'
    $threw = $false
    try { Remove-Item -LiteralPath $dll -Force } catch { $threw = $true }
    Check $threw 'a loaded DLL cannot be deleted (the defect)'

    $left = @(foreach ($file in $dll, $other, (Join-Path $dir 'absent.dll')) { Remove-InstalledFile $file })
    Check ($left.Count -eq 1 -and $left[0].Original -eq $dll) 'one record, for the held file'
    Check (!(Test-Path $dll) -and !(Test-Path $other)) 'no file under the installed names'
    Check ((Test-Path $left[0].Path) -and $left[0].DeleteAtRestart -and $script:asked.Count -eq 1 -and $script:asked[0] -eq $left[0].Path) 'only the new name is deleted at the restart'
    Write-LeftFile $left
    Copy-Item (Join-Path $env:windir 'System32\version.dll') $dll   # the next package
    $kept = @(Clear-LeftFile)
    Check ($kept.Count -eq 1 -and @(Read-LeftFile).Count -eq 1 -and (Test-Path $dll)) 'still held: the record stays, the new file too'
    $child.Kill(); $child.WaitForExit(); $child = $null
    Check (@(Clear-LeftFile).Count -eq 0 -and !(Test-Path $left[0].Path) -and (Test-Path $dll) -and !(Test-Path $LeftFiles)) 'the next run removes it'

    # A file that cannot be renamed either stays under its name.
    $stream = [IO.File]::Open($dll, 'Open', 'Read', 'Read')
    try { $stuck = @(Remove-InstalledFile $dll) } finally { $stream.Dispose() }
    Check ($stuck.Count -eq 1 -and $stuck[0].Path -eq $dll -and $stuck[0].Sha256 -and !$stuck[0].DeleteAtRestart -and $script:asked.Count -eq 1) 'not renamed: recorded, nothing at the restart'
    Write-LeftFile $stuck
    Set-Content $dll 'a newer package'
    Check (@(Clear-LeftFile).Count -eq 0 -and (Test-Path $dll)) 'a newer file under the name is kept'
    Copy-Item (Join-Path $env:windir 'System32\version.dll') $dll -Force
    Write-LeftFile $stuck
    Check (@(Clear-LeftFile).Count -eq 0 -and !(Test-Path $dll)) 'the recorded file under its name goes'
    New-Item -ItemType Directory -Force (Split-Path $LeftFiles -Parent) | Out-Null
    Set-Content $LeftFiles '{broken'
    Check (@(Clear-LeftFile 3>$null).Count -eq 0) 'a broken list does not stop the removal'
    $foreign = Join-Path $dir 'foreign.dll'
    Set-Content $foreign 'not ours'
    Write-LeftFile @([pscustomobject]@{ Path = $foreign; Original = 'x'; Sha256 = $null })
    Check (@(Clear-LeftFile).Count -eq 0 -and (Test-Path $foreign)) 'a list with a foreign path deletes nothing'
    "LEFT_FILES_PASS $script:checks checks"
} finally {
    if ($child) { $child.Kill(); $child.WaitForExit() }
    Remove-Item -LiteralPath $dir -Recurse -Force
}
