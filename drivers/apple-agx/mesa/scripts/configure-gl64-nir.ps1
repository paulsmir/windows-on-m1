# 64-bit OpenGL ICDs: the x64 and ARM64 counterparts of configure-x86-nir.ps1
# (the pinned Mesa tree with the WGL frontend, the GL state tracker and the GLSL
# compiler, softpipe only as Mesa's own control). build-icd64-from-source.ps1
# links from these trees. Always release assertions off
# (b_ndebug), as every packaged binary. The builder is x64: x64 is a native
# Meson build with clang-cl named by CC/CXX as X64B1's was, ARM64 a cross build
# whose executables are linked but never run.
param([ValidateSet('x64','arm64')][string]$Architecture='x64',[string]$Name='',[int]$Jobs=4)
if(!$Name){$Name="nir-$Architecture-gl-unsigned-ndebug"}
$builderRoot = if ($env:APPLE_AGX_BUILDER_ROOT) { $env:APPLE_AGX_BUILDER_ROOT } else { 'C:\Users\pauls\APB12E~1\active' }  # builder root: APPLE AGX\active (8.3 alias, no space)
$ErrorActionPreference='Stop'
$root="$builderRoot\AD04-fullcompiler-001"
# the pinned Mesa tree with the unsigned bit-fields of project-shader-info-abi.py in shader_info.h: the one of the D3D drivers
$mesa="$builderRoot\EXP1811-x64-mesa-projected-source\mesa"
if((Get-FileHash "$mesa\src\compiler\shader_info.h").Hash -ne '551fc36c52943b400bca9a1c7df094f0972609a1c7ba538ce9d3205bc80188ee'){throw "shader_info.h of $mesa is not the output of project-shader-info-abi.py"}
$tool='C:\VS2022Community\VC\Tools\MSVC\14.44.35207'
$kit='C:\Program Files (x86)\Windows Kits\10'
$clang="$builderRoot\AD04-asahi-windows-compiler\llvm20\bin"
$env:PATH="$root\winflex;$root\venv\Scripts;$clang;$tool\bin\HostX64\x64;"+$env:PATH
$env:INCLUDE="$tool\include;$kit\Include\10.0.26100.0\ucrt;$kit\Include\10.0.26100.0\shared;$kit\Include\10.0.26100.0\um"
$env:LIB="$tool\lib\$Architecture;$kit\Lib\10.0.26100.0\ucrt\$Architecture;$kit\Lib\10.0.26100.0\um\$Architecture"
$cross=@()
if($Architecture -eq 'x64'){$env:CC='clang-cl';$env:CXX='clang-cl';$env:CC_LD='lld-link';$env:CXX_LD='lld-link'}
else{$cross=@('--cross-file',"$root\compiler-arm64.ini")}
$cppForced="/FI$root\uatomic_clang_compat.h"
if($Architecture -eq 'arm64'){
 # The GLSL compiler's ir.h puts mesa::float16_t into the global namespace; the
 # C runtime's wchar.h later brings arm_neon.h, whose float16_t is another type.
 $neon="$root\neon_float16_compat.h"
 Set-Content -LiteralPath $neon -Encoding Ascii -Value "#pragma once`n#include `"uatomic_clang_compat.h`"`n#define float16_t neon_float16_t`n#include <arm_neon.h>`n#undef float16_t"
 $cppForced="/FI$neon"
}
if(Test-Path "$root\$Name"){throw "Preserve existing configure $Name"}
$out=Join-Path $root ("$Architecture-gl-config-"+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $out | Out-Null
$args=@('setup',"$root\$Name",$mesa)+$cross+@(
 '--buildtype=debugoptimized','--wrap-mode=nofallback',
 '-Dplatforms=windows','-Dgallium-drivers=softpipe','-Dvulkan-drivers=[]','-Dopengl=true',
 '-Dgles1=disabled','-Dgles2=disabled','-Dglx=disabled','-Degl=disabled',
 '-Dgbm=disabled','-Dllvm=disabled','-Dshared-glapi=disabled','-Dxmlconfig=disabled',
 '-Dexpat=disabled','-Dzlib=disabled','-Dzstd=disabled','-Dbuild-tests=false','-Db_ndebug=true',
 "-Dc_args=/FI$root\uatomic_clang_compat.h","-Dcpp_args=$cppForced")
# python -m: the venv's launcher executables carry the directory it was made in
$p=Start-Process "$root\venv\Scripts\python.exe" -ArgumentList (@('-m','mesonbuild.mesonmain')+$args) -PassThru -NoNewWindow -RedirectStandardOutput "$out\stdout.log" -RedirectStandardError "$out\stderr.log"
# not -Wait: it also waits for the compiler's lingering helper processes
$null=$p.Handle;$p.WaitForExit()
@{exit=$p.ExitCode;arguments=$args;scope="$Architecture configure with the WGL frontend"}|ConvertTo-Json|Set-Content "$out\result.json"
Write-Output "CONFIGURE_EXIT=$($p.ExitCode) EVIDENCE=$out"
Get-Content "$out\stdout.log" -Tail 12
Get-Content "$out\stderr.log" -Tail 6
if($p.ExitCode){exit $p.ExitCode}
$log="$root\$Name\ninja-build.log"
$ErrorActionPreference='Continue'
& "$root\venv\Scripts\python.exe" -m ninja -C "$root\$Name" -k 0 -j $Jobs *> $log
$code=$LASTEXITCODE
"NINJA_EXIT=$code"
Select-String -Path $log -Pattern 'error:|FAILED:' | Select -First 20 | %{ $_.Line.Substring(0,[Math]::Min(300,$_.Line.Length)) }
Get-Content $log -Tail 3
exit $code
