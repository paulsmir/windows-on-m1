# Build the x86 Mesa tree configured by configure-x86-nir.ps1 (all targets,
# including libgallium_wgl/opengl32 softpipe controls and the static GL/NIR
# libraries the x86 ICD links). Writes ninja output beside the build.
param([string]$Name='nir-x86-gl-unsigned-ndebug',[int]$Jobs=4)
$builderRoot = if ($env:APPLE_AGX_BUILDER_ROOT) { $env:APPLE_AGX_BUILDER_ROOT } else { 'C:\Users\pauls\APB12E~1\active' }  # builder root: APPLE AGX\active (8.3 alias, no space)
$ErrorActionPreference='Stop'
$root="$builderRoot\AD04-fullcompiler-001"
# the pinned Mesa tree with the unsigned bit-fields of project-shader-info-abi.py in shader_info.h: the one of configure-x86-nir.ps1
$mesa="$builderRoot\EXP1811-x64-mesa-projected-source\mesa"
if((Get-FileHash "$mesa\src\compiler\shader_info.h").Hash -ne '551fc36c52943b400bca9a1c7df094f0972609a1c7ba538ce9d3205bc80188ee'){throw "shader_info.h of $mesa is not the output of project-shader-info-abi.py"}
$source=(Get-Content "$root\$Name\meson-info\meson-info.json" -Raw | ConvertFrom-Json).directories.source
if($source -notmatch 'EXP1811-x64-mesa-projected-source[\\/]mesa$'){throw "$Name was configured from $source, not from $mesa"}
$tool='C:\VS2022Community\VC\Tools\MSVC\14.44.35207'
$kit='C:\Program Files (x86)\Windows Kits\10'
$clang="$builderRoot\AD04-asahi-windows-compiler\llvm20\bin"
$env:PATH="$root\winflex;$root\venv\Scripts;$clang;$tool\bin\HostX64\x86;$tool\bin\HostX64\x64;"+$env:PATH
$env:INCLUDE="$tool\include;$kit\Include\10.0.26100.0\ucrt;$kit\Include\10.0.26100.0\shared;$kit\Include\10.0.26100.0\um"
$env:LIB="$tool\lib\x86;$kit\Lib\10.0.26100.0\ucrt\x86;$kit\Lib\10.0.26100.0\um\x86"
$log="$root\$Name\ninja-build.log"
# clang's warnings on stderr are no error, the exit code is
$ErrorActionPreference='Continue'
& "$root\venv\Scripts\python.exe" -m ninja -C "$root\$Name" -k 0 -j $Jobs *> $log
$code=$LASTEXITCODE
"NINJA_EXIT=$code"
Select-String -Path $log -Pattern 'error:|FAILED:' | Select -First 20 | %{ $_.Line.Substring(0,[Math]::Min(300,$_.Line.Length)) }
Get-Content $log -Tail 3
exit $code
