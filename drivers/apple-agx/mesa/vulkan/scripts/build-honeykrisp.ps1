# Configure and build the projected Mesa tree (prepare-honeykrisp.py) with
# clang-cl. No install, no driver change: the results stay in -Build.
param(
  [Parameter(Mandatory=$true)][ValidateSet('arm64','x64')][string]$Architecture,
  [Parameter(Mandatory=$true)][string]$Source,        # projected tree
  [Parameter(Mandatory=$true)][string]$Build,         # build directory
  [Parameter(Mandatory=$true)][string]$Pregenerated,  # files of pregenerated.lock.json
  [Parameter(Mandatory=$true)][string]$Vulkan,        # copy of this vulkan directory
  [double]$MinimumFreeGB=4.0,
  [string]$Targets=''
)
$ErrorActionPreference='Stop'
$builderRoot = if ($env:APPLE_AGX_BUILDER_ROOT) { $env:APPLE_AGX_BUILDER_ROOT } else { throw 'APPLE_AGX_BUILDER_ROOT is not set' }
$free=(Get-PSDrive C).Free/1GB
if($free -lt $MinimumFreeGB){ throw "C: has $([math]::Round($free,2)) GB free, the gate is $MinimumFreeGB" }

$root="$builderRoot\AD04-fullcompiler-001"
$tool='C:\VS2022Community\VC\Tools\MSVC\14.44.35207'
$kit='C:\Program Files (x86)\Windows Kits\10'
$clang="$builderRoot\AD04-asahi-windows-compiler\llvm20\bin"
$env:PATH="$root\winflex;$root\venv\Scripts;$clang;$tool\bin\HostX64\x64;$kit\bin\10.0.26100.0\x64;"+$env:PATH
$env:INCLUDE="$tool\include;$kit\Include\10.0.26100.0\ucrt;$kit\Include\10.0.26100.0\shared;$kit\Include\10.0.26100.0\um"
$env:LIB="$tool\lib\$Architecture;$kit\Lib\10.0.26100.0\ucrt\$Architecture;$kit\Lib\10.0.26100.0\um\$Architecture"
$env:AGX_VK_PREGENERATED=$Pregenerated

if(-not (Test-Path "$Build\build.ninja")){
  New-Item -ItemType Directory -Force $Build | Out-Null
  $slash={ param($p) $p.Replace('\','/') }
  $python=& $slash "$root\venv\Scripts\python.exe"
  $clc=& $slash "$Vulkan\scripts\pregenerated-clc.py"
  $programs=foreach($name in 'mesa_clc','vtn_bindgen2','asahi_clc'){ "$name = ['$python', '$clc', '$name']" }
  $bin=& $slash $clang
  $triple=if($Architecture -eq 'arm64'){ 'aarch64-pc-windows-msvc' } else { 'x86_64-pc-windows-msvc' }
  $compilers=@("c = ['$bin/clang-cl.exe', '--target=$triple']","cpp = ['$bin/clang-cl.exe', '--target=$triple']",
    "ar = '$bin/llvm-lib.exe'","strip = '$bin/llvm-strip.exe'")
  $flags="['/FI$(& $slash "$root\uatomic_clang_compat.h")', '/FI$(& $slash "$Source\src\asahi\win32\include\agx_win32_compat.h")', '/I$(& $slash "$Source\src\asahi\win32\include")', '-Wsigned-enum-bitfield', '-Werror=shift-count-overflow', '-Werror=microsoft-enum-value', '/clang:--warning-suppression-mappings=$(& $slash "$Source\src\asahi\win32\enum-value-suppressions.txt")']"
  $options=@('[built-in options]',"c_args = $flags","cpp_args = $flags")
  $native=@('[binaries]')+$programs
  $machine=@()
  if($Architecture -eq 'arm64'){
    $cross=@('[binaries]')+$compilers+@('[host_machine]',"system = 'windows'","cpu_family = 'aarch64'","cpu = 'arm64'","endian = 'little'",'[properties]','needs_exe_wrapper = true')+$options
    [IO.File]::WriteAllLines("$Build-cross.ini",[string[]]$cross)
    $machine=@('--cross-file',"$Build-cross.ini")
  } else { $native+=$compilers+$options }
  [IO.File]::WriteAllLines("$Build-native.ini",[string[]]$native)
  # not meson.exe: the launcher holds the path the venv had before it was moved
  & "$root\venv\Scripts\python.exe" -m mesonbuild.mesonmain setup $Build $Source --native-file "$Build-native.ini" @machine `
    --buildtype=release -Db_ndebug=false --wrap-mode=nofallback `
    -Dplatforms=windows -Dvulkan-drivers=asahi '-Dgallium-drivers=[]' '-Dtools=[]' '-Dvulkan-layers=[]' `
    -Dmesa-clc=system -Dprecomp-compiler=system `
    -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dgbm=disabled `
    -Dllvm=disabled -Dspirv-tools=disabled -Dxmlconfig=disabled -Dexpat=disabled -Dzlib=disabled -Dzstd=disabled `
    -Dbuild-tests=false
  if($LASTEXITCODE){ throw "meson exit $LASTEXITCODE" }
}
[string[]]$list=if($Targets){ $Targets.Split(',') } else { @('src/asahi/vulkan/vulkan_asahi.dll') }
& "$root\venv\Scripts\ninja.exe" -C $Build -k 0 @list
if($LASTEXITCODE){ throw "ninja exit $LASTEXITCODE" }
Write-Output "BUILD_OK $Architecture free_gb=$([math]::Round((Get-PSDrive C).Free/1GB,2))"
