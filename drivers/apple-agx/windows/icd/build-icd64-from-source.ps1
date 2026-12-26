# Builds the x86, x64 or ARM64 OpenGL ICD from one source archive (source.zip and
# source-manifest.json in -Inputs): compiler evidence, native Asahi state and
# runtime closure against the Mesa build of configure-x86-nir.ps1 -NDebug or configure-gl64-nir.ps1, then
# build-icd-x86.ps1 -Architecture and the gates of a packaged binary. -Out must not exist.
param([Parameter(Mandatory=$true)][string]$Inputs,[Parameter(Mandatory=$true)][string]$Out,
 [ValidateSet('x86','x64','arm64')][string]$Architecture='x64',
 [int]$PackageBuild=0)
if($Architecture -ne 'x86' -and !$PackageBuild){throw 'a 64-bit ICD needs -PackageBuild'}
$builderRoot=if($env:APPLE_AGX_BUILDER_ROOT){$env:APPLE_AGX_BUILDER_ROOT}else{'C:\Users\pauls\APB12E~1\active'}  # builder root: APPLE AGX\active (8.3 alias, no space)
$ErrorActionPreference='Stop';$ProgressPreference='SilentlyContinue'
# the pinned Mesa tree with the unsigned bit-fields of project-shader-info-abi.py in shader_info.h: the one of the D3D drivers
$mesa="$builderRoot\EXP1811-x64-mesa-projected-source\mesa";$build="$builderRoot\AD04-fullcompiler-001\nir-$Architecture-gl-unsigned-ndebug"
if((Get-FileHash "$mesa\src\compiler\shader_info.h").Hash -ne '551fc36c52943b400bca9a1c7df094f0972609a1c7ba538ce9d3205bc80188ee'){throw "shader_info.h of $mesa is not the output of project-shader-info-abi.py"}
$venv="$builderRoot\AD04-fullcompiler-001\venv\Scripts\python.exe"
$py='C:\Users\pauls\AppData\Local\Programs\Python\Python313\python.exe'
$clang="$builderRoot\AD04-asahi-windows-compiler\llvm20\bin"
$tool='C:\VS2022Community\VC\Tools\MSVC\14.44.35207';$kit='C:\Program Files (x86)\Windows Kits\10'
if(Test-Path $Out){throw 'FRESH_OUTPUT_REQUIRED'}
New-Item -ItemType Directory $Out|Out-Null
$src=Join-Path $Out 'source'
Expand-Archive -LiteralPath (Join-Path $Inputs 'source.zip') -DestinationPath $src
function Run([string]$exe,[string]$label,[string[]]$argv,[int]$seconds){
 $so=Join-Path $Out "$label.stdout";$se=Join-Path $Out "$label.stderr"
 $p=Start-Process -FilePath $exe -ArgumentList $argv -PassThru -NoNewWindow -RedirectStandardOutput $so -RedirectStandardError $se
 $null=$p.Handle  # keeps ExitCode readable
 if(-not $p.WaitForExit($seconds*1000)){& taskkill.exe /PID $p.Id /T /F|Out-Null;throw "$label TIMEOUT"}
 "$label exit $($p.ExitCode) $([DateTime]::UtcNow.ToString('HH:mm:ss'))"|Out-Host
 if($p.ExitCode){Get-Content $so -Tail 15|Out-Host;Get-Content $se -Tail 15|Out-Host;throw "$label FAILED"}
}
$identity=Join-Path $build 'source-root.json'
if(!(Test-Path $identity)){[ordered]@{mesa_source=$mesa;mesa_build=$build;shader_info_sha256=(Get-FileHash (Join-Path $mesa 'src\compiler\shader_info.h')).Hash.ToLower()}|ConvertTo-Json|Set-Content -LiteralPath $identity -Encoding UTF8}
$env:PATH="$clang;$tool\bin\HostX64\$Architecture;$tool\bin\HostX64\x64;"+$env:PATH
$env:INCLUDE="$tool\include;$kit\Include\10.0.26100.0\ucrt;$kit\Include\10.0.26100.0\shared;$kit\Include\10.0.26100.0\um"
$env:LIB="$tool\lib\$Architecture;$kit\Lib\10.0.26100.0\ucrt\$Architecture;$kit\Lib\10.0.26100.0\um\$Architecture"
$scripts=Join-Path $src 'drivers\apple-agx\mesa\scripts'
Run $py 'evidence' @('-B',(Join-Path $scripts 'build-full-asahi.py'),'--architecture',$Architecture,'--mesa-build',$build,'--mesa-source',$mesa) 900
$m=[regex]::Match((Get-Content (Join-Path $Out 'evidence.stdout') -Raw),'(?:BUILD_LINK_EXECUTE_PASS|ARM64_BUILD_LINK_PASS EXECUTION=NOT_RUN) EVIDENCE=(C:\\[^\r\n]+)')
if(!$m.Success){throw 'EVIDENCE_ABSENT'}
$state=Join-Path $Out 'native-source';$closure=Join-Path $Out 'closure';$icd=Join-Path $Out 'icd'
Run $venv 'prepare' @((Join-Path $scripts 'build-native-asahi-state.py'),'--output',$state,'--windows-platform-declarations','--native-batch-lifecycle','--gpuva','--prepare-only','--architecture',$Architecture,'--project',$src,'--mesa-build',$build,'--mesa-source',$mesa) 300
Run $venv 'closure' @((Join-Path $scripts 'build-asahi-runtime-closure.py'),'--project',$src,'--architecture',$Architecture,'--native-source',$state,'--output',$closure,'--gpuva','--source-manifest',(Join-Path $Inputs 'source-manifest.json'),'--mesa-source',$mesa,'--mesa-build',$build,'--compiler-evidence',$m.Groups[1].Value) 1800
Run 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe' 'icd-link' @('-NoProfile','-ExecutionPolicy','Bypass','-File',(Join-Path $src 'drivers\apple-agx\windows\icd\build-icd-x86.ps1'),'-Architecture',$Architecture,'-Repository',$src,'-Closure',$closure,'-Out',$icd,'-MesaBuild',$build,'-PackageBuild',$PackageBuild) 900
$dll=Join-Path $icd (@{x86='libgallium_wgl.dll';x64='AppleAgxOpenGLX64.dll';arm64='AppleAgxOpenGLArm64.dll'}[$Architecture])
if(!(Test-Path $dll)){throw 'ICD_ABSENT'}
Run $py 'crt-asserts' @('-I','-S','-B',(Join-Path $src 'drivers\apple-agx\render-admission\scripts\check_no_crt_asserts.py'),$dll) 120
"ICD_$($Architecture.ToUpper())_PASS "+(Get-FileHash $dll).Hash
