# Makes dxv_next_shaders.h from dxv_next.hlsl (builder only; the compiler of the Windows SDK, which also signs).
param([string]$Source = $PSScriptRoot, [string]$Out = "$PSScriptRoot\dxv_next_shaders.h")
$dxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\dxc.exe'
$text = "/* Made by build-next-shaders.ps1 from dxv_next.hlsl. */`n"; $failed = 0
foreach ($s in @('tier3', 'cs_6_0'), @('barriers', 'cs_6_0'), @('heap', 'cs_6_6'), @('quads', 'cs_6_6'), @('row', 'cs_6_6'), @('vs', 'vs_6_6'), @('ps', 'ps_6_6')) {
  $file = "$env:TEMP\dxv_next_$($s[0]).dxil"
  & $dxc -nologo -WX -Qstrip_debug -Qstrip_reflect -T $s[1] -E $s[0] -Fo $file "$Source\dxv_next.hlsl" 2>&1 | ForEach-Object { "$_" }
  if ($LASTEXITCODE) { $failed = 1; continue }
  $bytes = [IO.File]::ReadAllBytes($file); Remove-Item $file
  $text += "static const unsigned char next_$($s[0])[] = {"
  for ($i = 0; $i -lt $bytes.Length; ++$i) { if ($i % 32 -eq 0) { $text += "`n    " }; $text += "$($bytes[$i])," }
  $text += "`n};`n"; "SHADER $($s[0]) $($s[1]) bytes=$($bytes.Length)"
}
if ($failed) { 'SHADERS_FAIL' } else { [IO.File]::WriteAllText($Out, $text); 'SHADERS_PASS' }
