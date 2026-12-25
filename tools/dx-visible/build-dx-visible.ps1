# Builds agx_dx_visible_{x86,x64,arm64}.exe next to the sources. Builder only; unsigned, static CRT, as the other probes.
param([string]$Source = $PSScriptRoot, [string]$Out = "$PSScriptRoot\out")
$ErrorActionPreference = 'Stop'
$tool = 'C:\VS2022Community\VC\Tools\MSVC\14.44.35207'; $kit = 'C:\Program Files (x86)\Windows Kits\10'; $v = '10.0.26100.0'
$env:INCLUDE = "$tool\include;$kit\Include\$v\ucrt;$kit\Include\$v\shared;$kit\Include\$v\um"
$files = 'dxv_runner.c', 'dxv_child.c', 'dxv_d3d8.c', 'dxv_d3d9.c', 'dxv_dxgi.c', 'dxv_render.c', 'dxv_render9.c', 'dxv_next.c', 'dxv_video.c', 'dxv_share.c', 'dxv_overlay9.c', 'dxv_gl.c', 'dxv_gdi.c', 'dxv_pattern.c', 'dxv_verdict.c', 'dxv_cases.c'
New-Item -ItemType Directory -Force $Out | Out-Null
$ErrorActionPreference = 'Continue'; $failed = 0
foreach ($arch in 'x86', 'x64', 'arm64') {
  $env:LIB = "$tool\lib\$arch;$kit\Lib\$v\ucrt\$arch;$kit\Lib\$v\um\$arch"
  $obj = "$Out\obj-$arch"; New-Item -ItemType Directory -Force $obj | Out-Null
  Push-Location $Source
  & "$tool\bin\Hostx64\$arch\cl.exe" /nologo /W4 /wd4201 /WX /O2 /MT /Brepro /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE $files "/Fo$obj/" "/Fe$Out\agx_dx_visible_$arch.exe" `
    /link /Brepro /SUBSYSTEM:CONSOLE user32.lib gdi32.lib advapi32.lib dwmapi.lib wtsapi32.lib powrprof.lib ole32.lib mfuuid.lib 2>&1 | ForEach-Object { "$_" }
  $rc = $LASTEXITCODE; Pop-Location; "ARCH $arch rc=$rc"; if ($rc) { $failed = 1 }
}
if (!$failed) { Get-ChildItem "$Out\*.exe" | ForEach-Object { (Get-FileHash $_.FullName).Hash.ToLower() + '  ' + $_.Name }; 'BUILD_PASS' } else { 'BUILD_FAIL' }
