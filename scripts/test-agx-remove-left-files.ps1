# The removal of a DLL that a running program holds (agx-remove-experiment-driver.ps1),
# on any Windows, elevated: no driver. Makes a new folder beside this script and a new
# key HKLM\SOFTWARE\AppleAgx-test-<guid>, and removes both. A child process loads a copy
# of a system DLL; the restart request and the driver store are stubs. Prints LEFT_FILES_PASS.
$ErrorActionPreference = 'Stop'
$source = Join-Path $PSScriptRoot 'agx-remove-experiment-driver.ps1'
$ast = [Management.Automation.Language.Parser]::ParseFile($source, [ref]$null, [ref]$null)
foreach ($name in 'Request-DeleteAtRestart', 'Remove-InstalledFile', 'Deny-LeftFile', 'Open-LeftKey', 'Read-LeftFile', 'Write-LeftFile',
                  'Get-LeftFolder', 'Clear-LeftFile') {
    $function = @($ast.FindAll({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true))
    if ($function.Count -ne 1) { throw "function absent: $name" }
    . ([scriptblock]::Create($function[0].Extent.Text))
}
$script:checks = 0
function Check([bool]$Good, [string]$What) { if (!$Good) { throw "LEFT_FILES_FAIL $What" }; ++$script:checks }
$guid = [guid]::NewGuid().ToString('N')
$dir = Join-Path $PSScriptRoot "agx-left-$guid"
New-Item -ItemType Directory $dir, "$dir\elsewhere" | Out-Null
$LeftKey = "SOFTWARE\AppleAgx-test-$guid"
$LeftRefused = New-Object Collections.ArrayList
$system = Join-Path ([Environment]::GetFolderPath('Windows')) 'System32'
$version = "$system\version.dll"
$dll = Join-Path $dir 'AppleAgxHeld.dll'
$other = Join-Path $dir 'AppleAgxOther.dll'
$child = $null
function Set-Raw([string]$Text) {
    $key = Open-LeftKey $true
    $key.Close()
    Set-ItemProperty "HKLM:\$LeftKey" -Name FilesLeft -Value $Text
}
function Entry($Path, $Original, $Sha256) { [pscustomobject]@{ Path = $Path; Original = $Original; Sha256 = $Sha256 } }
function Clear-Quiet { $LeftRefused.Clear(); @(Clear-LeftFile 3>$null) }
# A bad entry: reported, nothing kept, a good entry behind it still works.
function Check-Refused($Bad, [string]$Reason, [string]$What) {
    $good = "$dir\AppleAgxGood.dll.left-$guid"
    Set-Content $good 'left'
    Write-LeftFile @($Bad, (Entry $good "$dir\AppleAgxGood.dll" $null))
    $kept = @(Clear-Quiet)
    Check ($kept.Count -eq 0 -and $LeftRefused.Count -eq 1 -and $LeftRefused[0] -like "*$Reason*" -and !(Test-Path $good)) "$What ($LeftRefused)"
}
try {
    # The real call, without the flag that registers a file: Windows registers
    # even a file that does not exist.
    Check (!(Request-DeleteAtRestart (Join-Path $dir 'absent.dll') 0)) 'MoveFileEx can be called'
    $folders = @(Get-LeftFolder 'dll')
    Check ($folders.Count -eq 2 -and $folders[0] -eq $system -and $folders[1] -like '*\SysWOW64') 'the real folders'
    Check (@(Get-LeftFolder 'sys' | Where-Object { $_ -notlike "$system\DriverStore\FileRepository\appleagxrenderadmission.inf_*" }).Count -eq 0) 'the real driver store folders'

    # Real folders: refused before the file is looked at. No file of a system folder is made or named that exists.
    $umd = "$system\AppleAgxRenderAdmissionUmd.dll"
    Check (!(Test-Path $umd)) 'this Windows has no AppleAgx driver'
    foreach ($bad in (Entry $umd "$system\AppleAgxOther.dll" $null), (Entry "$system\kernel32.dll" "$system\kernel32.dll" $null),
                     (Entry "\\localhost\c$\Windows\System32\AppleAgxA.dll" "\\localhost\c$\Windows\System32\AppleAgxA.dll" $null),
                     (Entry "\\?\$umd" "\\?\$umd" $null), (Entry "$system\..\System32\AppleAgxA.dll" "$system\..\System32\AppleAgxA.dll" $null),
                     (Entry "$system\drivers\AppleAgxA.dll" "$system\drivers\AppleAgxA.dll" $null),
                     (Entry "$system\AppleAgxA.sys" "$system\AppleAgxA.sys" $null), (Entry "${umd}:x" "${umd}:x" $null)) {
        Write-LeftFile @($bad)
        Check (@(Clear-Quiet).Count -eq 0 -and $LeftRefused.Count -eq 1) "real folders: $($bad.Path)"
    }

    $script:asked = @(); $script:staged = $false; $script:askedStaged = 0
    function Request-DeleteAtRestart([string]$Path) { $script:asked += $Path; return $true }
    function Get-LeftFolder([string]$Extension) { if ($Extension -eq 'dll') { $dir } else { "$dir\store" } }
    function Test-PackageStaged { ++$script:askedStaged; $script:staged }

    Copy-Item $version $dll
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
    Copy-Item $version $dll   # the next package
    $script:staged = $true
    $kept = @(Clear-Quiet)
    Check ($kept.Count -eq 1 -and @(Read-LeftFile).Count -eq 1 -and (Test-Path $dll)) 'still held: the record stays, the new file too'
    $child.Kill(); $child.WaitForExit(); $child = $null
    Check (@(Clear-Quiet).Count -eq 0 -and !(Test-Path $left[0].Path) -and (Test-Path $dll) -and @(Read-LeftFile).Count -eq 0) 'the next run removes it, also with a package staged'
    Check ($script:askedStaged -eq 0 -and $LeftRefused.Count -eq 0) 'a renamed file needs no look at the staged packages'

    # A file that cannot be renamed either stays under its name.
    $stream = [IO.File]::Open($dll, 'Open', 'Read', 'Read')
    try { $stuck = @(Remove-InstalledFile $dll) } finally { $stream.Dispose() }
    Check ($stuck.Count -eq 1 -and $stuck[0].Path -eq $dll -and $stuck[0].Sha256 -and !$stuck[0].DeleteAtRestart -and $script:asked.Count -eq 1) 'not renamed: recorded, nothing at the restart'
    Write-LeftFile $stuck
    Copy-Item $version $dll -Force
    Check (@(Clear-Quiet).Count -eq 1 -and (Test-Path $dll) -and @(Read-LeftFile).Count -eq 1) 'a staged package: the new file with the same content is kept'
    function Test-PackageStaged { throw 'no answer' }
    Check (@(Clear-Quiet).Count -eq 1 -and (Test-Path $dll) -and $LeftRefused.Count -eq 1) 'staged packages unknown: nothing deleted, the record stays'
    function Test-PackageStaged { $script:staged }
    $script:staged = $false
    Write-LeftFile $stuck
    Set-Content $dll 'another file'
    Check (@(Clear-Quiet).Count -eq 0 -and (Test-Path $dll) -and $LeftRefused[0] -like '*another file now*') 'another file under the name is kept'
    Copy-Item $version $dll -Force
    Write-LeftFile $stuck
    Check (@(Clear-Quiet).Count -eq 0 -and !(Test-Path $dll) -and $LeftRefused.Count -eq 0) 'no package staged: the recorded file under its name goes'

    # Bad entries, each with a good one behind it
    Copy-Item $version $dll
    $hash = (Get-FileHash $dll).Hash
    $elsewhere = "$dir\elsewhere\AppleAgxHeld.dll"
    Copy-Item $version $elsewhere
    Check-Refused (Entry $dll $other $hash) 'another original name' 'the UMD with another Original'
    Check-Refused (Entry $dll $dll $null) 'no hash' 'an installed name without a hash'
    Check-Refused ([pscustomobject]@{}) 'without paths' 'an empty entry'
    Check-Refused $null 'without paths' 'a null entry'
    Check-Refused (Entry 5 @(1) $null) 'without paths' 'paths that are no text'
    Check-Refused (Entry $elsewhere $elsewhere $hash) 'not a folder' 'another folder'
    Check-Refused (Entry "$dir\store\..\AppleAgxHeld.dll" "$dir\store\..\AppleAgxHeld.dll" $hash) 'not a folder' 'a path with ..'
    $unc = '\\localhost\' + $dll.Replace(':', '$')
    Check-Refused (Entry $unc $unc $hash) 'not a folder' 'a network path'
    Check-Refused (Entry "$unc.left-$guid" $unc $hash) 'not a folder' 'a renamed file on a network path'
    $link = "$dir\AppleAgxLink.dll.left-$guid"
    New-Item -ItemType SymbolicLink -Path $link -Target $elsewhere | Out-Null
    Check-Refused (Entry $link "$dir\AppleAgxLink.dll" $hash) 'reparse point' 'a link as the file'
    Check ((Test-Path $link) -and (Test-Path $elsewhere)) 'the link and its target stay'
    New-Item -ItemType Junction -Path "$dir\store" -Target "$dir\elsewhere" | Out-Null
    $sys = "$dir\store\AppleAgxA.sys.left-$guid"
    Set-Content "$dir\elsewhere\AppleAgxA.sys.left-$guid" 'x'
    Check-Refused (Entry $sys "$dir\store\AppleAgxA.sys" $null) 'reparse point' 'a link as the folder'
    Check ((Test-Path $dll) -and (Test-Path $elsewhere) -and (Test-Path "$dir\elsewhere\AppleAgxA.sys.left-$guid")) 'no named file was deleted'
    foreach ($text in '[{}]', '[null]', '5', '"x"', '{broken', '[[1]]') {
        Set-Raw $text
        Check (@(Clear-Quiet).Count -eq 0 -and $LeftRefused.Count -eq 1) "the list $text"
    }

    # An ordinary user: this user's token without the administrators group
    Add-Type -Namespace T -Name Safer -MemberDefinition @'
[DllImport("advapi32.dll", SetLastError=true)] public static extern bool SaferCreateLevel(uint scope, uint level, uint flags, out IntPtr handle, IntPtr none);
[DllImport("advapi32.dll", SetLastError=true)] public static extern bool SaferComputeTokenFromLevel(IntPtr level, IntPtr token, out IntPtr result, uint flags, IntPtr none);
[DllImport("advapi32.dll", SetLastError=true)] public static extern bool SaferCloseLevel(IntPtr level);
'@
    $level = [IntPtr]::Zero; $token = [IntPtr]::Zero
    Check ([T.Safer]::SaferCreateLevel(2, 0x20000, 1, [ref]$level, [IntPtr]::Zero)) 'the level of a normal user'
    Check ([T.Safer]::SaferComputeTokenFromLevel($level, [IntPtr]::Zero, [ref]$token, 0, [IntPtr]::Zero)) 'a token of a normal user'
    [void][T.Safer]::SaferCloseLevel($level)
    function Try-Key([string]$Name, [string]$Action) {
        # what the user gets: 'done' or the kind of the error
        $user = [Security.Principal.WindowsIdentity]::Impersonate($token)
        try {
            $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
            if ($me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { return 'administrator' }
            $root = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')
            if ($Action -eq 'read') { return [string]$root.OpenSubKey($Name).GetValue('FilesLeft') }
            if ($Action -eq 'create') { [void]$root.CreateSubKey($Name) }
            if ($Action -eq 'write') { $root.OpenSubKey($Name, $true).SetValue('FilesLeft', '[]') }
            if ($Action -eq 'delete') { $root.DeleteSubKey($Name) }
            if ($Action -eq 'permissions') { [void]$root.OpenSubKey($Name, 'ReadWriteSubTree', 'ChangePermissions') }
            return 'done'
        } catch { return $_.Exception.GetBaseException().GetType().Name } finally { $user.Undo(); $user.Dispose() }
    }
    Set-Raw '[{"a":1}]'
    Check ((Try-Key $LeftKey 'read') -eq '[{"a":1}]') 'the user can read the list'
    foreach ($action in 'write', 'delete', 'permissions') {
        $answer = Try-Key $LeftKey $action
        Check ($answer -in 'SecurityException', 'UnauthorizedAccessException') "a normal user, ${action}: $answer"
    }
    $answer = Try-Key "SOFTWARE\AppleAgx-user-$guid" 'create'
    Check ($answer -in 'SecurityException', 'UnauthorizedAccessException') "a normal user, create: $answer"
    Check ((Get-ItemProperty "HKLM:\$LeftKey").FilesLeft -eq '[{"a":1}]') 'the list is unchanged'

    # A key that others may change is neither read nor written.
    $good = "$dir\AppleAgxGood.dll.left-$guid"
    Set-Content $good 'left'
    foreach ($sddl in 'O:BAG:BAD:P(A;CI;KA;;;SY)(A;CI;KA;;;BA)(A;CI;KRKW;;;BU)', 'O:BAG:BAD:P(A;CI;KA;;;SY)(A;CI;KA;;;BA)(A;CI;WD;;;AU)',
                      "O:$([Security.Principal.WindowsIdentity]::GetCurrent().User.Value)G:BAD:P(A;CI;KA;;;SY)(A;CI;KA;;;BA)") {
        Remove-Item "HKLM:\$LeftKey" -ErrorAction SilentlyContinue
        Write-LeftFile @(Entry $good "$dir\AppleAgxGood.dll" $null)
        $before = (Get-ItemProperty "HKLM:\$LeftKey").FilesLeft
        $acl = New-Object Security.AccessControl.RegistrySecurity
        $acl.SetSecurityDescriptorSddlForm($sddl)
        $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64').OpenSubKey($LeftKey, 'ReadWriteSubTree', 'ChangePermissions, TakeOwnership')
        $key.SetAccessControl($acl); $key.Close()
        Check (@(Clear-Quiet).Count -eq 0 -and $LeftRefused.Count -eq 2 -and (Test-Path $good)) "key refused: $sddl ($LeftRefused)"
        Check ((Get-ItemProperty "HKLM:\$LeftKey").FilesLeft -eq $before) 'and not written'
    }
    "LEFT_FILES_PASS $script:checks checks"
} finally {
    if ($child) { $child.Kill(); $child.WaitForExit() }
    Remove-Item "HKLM:\$LeftKey" -Recurse -ErrorAction SilentlyContinue
    # the links first, so that nothing is deleted through them
    if (Test-Path "$dir\store") { [IO.Directory]::Delete("$dir\store") }
    Remove-Item -LiteralPath $dir -Recurse -Force
}
