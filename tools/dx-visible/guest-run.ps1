# Runs dx-visible inside the desktop session of the guest (started by the task of arm.ps1). Own folder only.
# The options come from the file <run>.options: an argument that begins with a dash would be taken for a parameter.
param([string]$Run = 'smoke', [int]$LimitSeconds = 200, [switch]$Trace)
$src = $PSScriptRoot; $o = "$src\$Run"; $options = (Get-Content "$src\$Run.options" -Raw).Trim()
New-Item -ItemType Directory -Force $o | Out-Null
Get-ChildItem $o -File | Remove-Item -Force
if ($Trace) { $env:APPLE_AGX_UMD_TRACE_FILE = "$o\umd.log" }
$p = Start-Process -FilePath "$src\agx_dx_visible_arm64.exe" -ArgumentList "run $options --out `"$o`"" -WorkingDirectory $o `
  -RedirectStandardOutput "$o\stdout.txt" -RedirectStandardError "$o\stderr.txt" -PassThru
$h = $p.Handle
if ($p.WaitForExit($LimitSeconds * 1000)) { $r = "RC $($p.ExitCode)" } else { $p.Kill(); $r = 'RC 5 TIMEOUT' }
"$r $((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ'))" | Set-Content "$o\done.txt"
