"""Build the real projected native runtime once, for the existing UMD executable.

The state builder owns all native platform/lifecycle projections. This builder
consumes that exact tree, rebuilds the proven nonfixture Asahi compiler inputs,
and archives runtime objects. Only the existing UmdContractTest link/execution
can establish executable closure; a successful archive alone does not do so.
"""
import argparse
import ctypes
import hashlib
import importlib.util
import json
import os
from pathlib import Path
# Builder root (APPLE AGX\active as its 8.3 alias, no space); override with APPLE_AGX_BUILDER_ROOT.
BUILDER = Path(os.environ.get('APPLE_AGX_BUILDER_ROOT', r'C:\Users\pauls\APB12E~1\active'))
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = (BUILDER / r'AD04-fullcompiler-001')
MESA = (BUILDER / r'AD04-d3d10-frontend-build\mesa')
CLANG = (BUILDER / r'AD04-asahi-windows-compiler\llvm20\bin')
GENERATED = (BUILDER / r'AD04-asahi-windows-compiler\b5\generated')
OWNER_GENERATED = (BUILDER / r'AD04-umd-owner-004-generated')
COMPILER_EVIDENCE = {
    'x64': ROOT / 'asahi-x64-4aac999030764fef813f32b1e0dcc7fd',
    'arm64': ROOT / 'asahi-arm64-37c472b7142e4e52a35fccf1b41da45a',
    # CS 1.6 ICD (32-bit hl.exe): fixture output byte-identical to x64.
    'x86': ROOT / 'asahi-x86-9fca8df7af384a0db9a109216f59d940',
}
LIBRARIES = ('src/compiler/nir/libnir.a', 'src/compiler/libcompiler.a',
             'src/util/libmesa_util.a', 'src/c11/impl/libmesa_util_c11.a',
             'src/util/blake3/libblake3.a')
# These Linux implementation units are replaced by the existing Windows native
# BO/construction owner; never archive two definitions of the same BO API.
OS_UNITS = {'agx_bo.c', 'agx_device.c', 'agx_device_virtio.c', 'agx_va.c'}
# Windows context/screen projection removes unsupported fd/server-sync entry
# points; its batch completion uses the existing composer ordered fence. The
# executable link must prove no Linux agx_fence API references remain.
OS_GALLIUM_UNITS = {'agx_fence.c'}
BRIDGES = ('agx_win32_asahi_bo.c', 'agx_win32_asahi_capture.c',
           'agx_win32_asahi_pipeline.c', 'agx_win32_asahi_batch.c',
           'agx_win32_asahi_scene.c',
           'agx_win32_asahi_runtime_test.c',
           # EXP3199: in-memory shader variant store (agx_disk_cache.c projection)
           'agx_win32_variant_cache.c',
           # EXP3286: finished shaders in the D3D12 runtime's cache
           'agx_win32_disk_cache.c')
GPUVA_BRIDGES = tuple(name for name in BRIDGES if name not in (
    'agx_win32_asahi_batch.c', 'agx_win32_asahi_runtime_test.c')) + (
    'agx_win32_gpuva.c', 'agx_win32_gpuva_batch.c',
    'agx_win32_sparse.c')  # C53 T2D: reserved-texture pages (agx_win32_asahi_bo.c)
FRONTEND_CPP = ('Adapter.cpp','Debug.cpp','Device.cpp','Draw.cpp','DxgiFns.cpp',
                'Format.cpp','InputAssembly.cpp','OutputMerger.cpp','Query.cpp',
                'Rasterizer.cpp','Resource.cpp','Shader.cpp','ShaderDump.cpp')
FRONTEND_C = ('ShaderParse.c','ShaderTGSI.c')
# D3D-H3: the DXBC parser and DXBC -> NIR translator (drivers/apple-agx/mesa/dxbc)
# the frontend uses behind APPLE_AGX_D3D_SHADER_NIR.
DXBC_C = ('dxbc_parse.c','dxbc_to_nir.c','dxbc_tir_gs.c','dxbc_minmax.c',  # C65: min/max filtering
          'dxbc_translation_cache.c')  # EXP3286: repeated translations of one shader
# D3D12 C44: the DXIL frontend (drivers/apple-agx/mesa/dxil) of the 64-bit D3D12
# UMDs, Mesa's spirv_to_nir (libvtn of the --mesa-build that provides libnir) and
# the dxil-spirv C library (8434b063, D3D12-C15-dxil-license-review.md; built
# /MD with the EXP1388 configuration, c44-build-dxspv.ps1). EXP1858: the source
# carries drivers/apple-agx/mesa/dxil/patches/dxil-spirv-0001-dxbc-udiv-operand-type
# (c49-dxspv-source, dxil_arithmetic.cpp SHA f90631e4...; c49-build-dxspv.ps1).
# (agx_dxil_program.c is compiled by the UMD project itself)
DXIL_UNITS = ('agx_dxil_to_nir.c', 'agx_dxil_checked.cpp')
DXIL_SPIRV_SOURCE = (BUILDER / r'c49-dxspv-source')
DXIL_SPIRV_BUILD = {'x64': (BUILDER / r'c49-dxspv-x64\build'),
                    'arm64': (BUILDER / r'c49-dxspv-arm64\build'),
                    # EXP1874B: the WOW64 D3D12 UMD (D3D9On12), the same c49 source
                    'x86': (BUILDER / r'c49-dxspv-x86\build')}
DXIL_SPIRV_LIBRARIES = ('dxil-spirv-c-static.lib', 'dxil-converter.lib', 'spirv-module.lib',
                        'bc/llvm-bc.lib', 'third_party/bc-decoder.lib', 'third_party/dxbc-spirv.lib',
                        'third_party/glslang-spirv-builder.lib', 'dxil-utils.lib', 'dxil-debug.lib')
# D3D-H2a: the D3D11 DDI table over the D3D10 frontend (drivers/apple-agx/mesa/d3d11).
D3D11_CPP = ('agx_d3d11_ddi.cpp', 'agx_wddm2_ddi.cpp',
             'agx_d3d11_planar.cpp', 'agx_d3d11_video.cpp')
# Actual Gallium helpers required by native context/resource/state construction.
# Further additions must follow real compile/link diagnostics, not dummy symbols.
AUX_UNITS = ('util/u_framebuffer.c', 'util/u_helpers.c', 'util/u_prim.c',
             'util/u_prim_restart.c', 'util/u_upload_mgr.c', 'util/u_surface.c',
             'util/u_transfer.c', 'util/u_transfer_helper.c', 'util/u_draw.c',
             'util/u_blitter.c', 'util/u_threaded_context.c')


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def windows_argv(command):
    argc = ctypes.c_int()
    parse = ctypes.windll.shell32.CommandLineToArgvW
    parse.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int)]
    parse.restype = ctypes.POINTER(ctypes.c_wchar_p)
    values = parse(command, ctypes.byref(argc))
    if not values:
        raise RuntimeError('Cannot parse pinned compiler command')
    try:
        return [values[i] for i in range(argc.value)]
    finally:
        ctypes.windll.kernel32.LocalFree(ctypes.cast(values, ctypes.c_void_p))


def compiler_flags(entry, architecture):
    flags = [a for a in windows_argv(entry['command'])[1:]
             if not a.startswith(('-I', '/I', '/Fo', '/Fd'))
             and a not in ('/c', '/showIncludes', '/Zi', entry['file'])]
    flags += ['/DHAVE_FUNC_ATTRIBUTE_PACKED=1', '/Gy']
    # long and an enumerator have 32 bits here: stop where 1ul << 58 or an enumerator with bit 32 loses its value
    flags += ['-Werror=shift-count-overflow', '-Werror=microsoft-enum-value',
              '/clang:--warning-suppression-mappings=' + str(Path(__file__).with_name('enum-value-suppressions.txt'))]
    target = {'arm64': 'aarch64-pc-windows-msvc', 'x86': 'i686-pc-windows-msvc'}.get(architecture)
    if target and not any(a.startswith('--target=') for a in flags):
        flags.append('--target=' + target)
    return flags


def meson_sources(path, variable):
    text = path.read_text()
    match = re.search(r'\b' + re.escape(variable) + r'\s*=\s*files\((.*?)\n\)', text, re.S)
    if not match:
        raise RuntimeError('Pinned Meson source graph missing: ' + str(path))
    return re.findall(r"'([^']+\.(?:c|cc|cpp))'", match.group(1))


def prepare_compiler_selftest_source(source, out):
    """Guard the pinned compiler self-test without changing its ABI headers."""
    anchor_line = b'#ifndef NDEBUG'
    guarded_line = b'#if !defined(NDEBUG) && !defined(_WIN32)'
    suffix = b'   bool selftest = !dump_shaders;'
    original = source.read_bytes()
    candidates = [(anchor_line + ending + suffix, guarded_line + ending + suffix)
                  for ending in (b'\n', b'\r\n')]
    matches = [(anchor, replacement) for anchor, replacement in candidates
               if original.count(anchor)]
    if len(matches) != 1 or original.count(matches[0][0]) != 1:
        raise RuntimeError('Ambiguous pinned compiler self-test anchor: ' + str(source))
    anchor, replacement = matches[0]
    destination = out / 'compiler-evidence' / source.name
    destination.parent.mkdir(parents=True, exist_ok=True)
    headers = {}
    for header in sorted(source.parent.glob('*.h')):
        target = destination.parent / header.name
        shutil.copy2(header, target)
        headers[header.name] = sha256(target)
    destination.write_bytes(original.replace(anchor, replacement, 1))
    provenance = {'baseline': str(source), 'before_sha256': hashlib.sha256(original).hexdigest(),
                  'selected': str(destination), 'after_sha256': sha256(destination),
                  'headers_sha256': headers}
    return destination, provenance


def prepare_opcode_flags_source(table, out):
    """EXP1306: the generated agx_opcodes.h declares AGX_IMMEDIATE_* as
    enumerators (1ull << i). Under the MSVC ABI an enumerator is an int, so a
    flag at bit 32 is 0: AGX_IMMEDIATE_SIMD_OP vanished from the opcode table,
    agx_pack never packed the reduction op and every simd_reduce/simd_prefix
    executed as AND. Compile the generated table beside a header that declares
    the same flags as 64-bit constants (the include directory goes first for
    every other unit)."""
    header = table.parent / 'agx_opcodes.h'
    text = header.read_bytes().decode()
    match = re.search(r'enum agx_immediate \{\r?\n(.*?)\r?\n\};\r?\n', text, re.S)
    if not match:
        raise RuntimeError('Pinned agx_immediate enum anchor missing: ' + str(header))
    flags = [re.fullmatch(r'\s*(AGX_IMMEDIATE_\w+) = \(1ull << (\d+)\),\r?', line)
             for line in match.group(1).split('\n')]
    if not flags or not all(flags) or [int(f.group(2)) for f in flags] != list(range(len(flags))):
        raise RuntimeError('Unexpected agx_immediate enum layout: ' + str(header))
    newline = '\r\n' if '\r\n' in match.group(0) else '\n'
    defines = ''.join('#define %s (1ull << %s)%s' % (f.group(1), f.group(2), newline) for f in flags)
    destination = out / 'compiler-opcodes'
    destination.mkdir(parents=True, exist_ok=True)
    projected = destination / 'agx_opcodes.h'
    projected.write_bytes((text[:match.start()] + '/* 64-bit flags: an MSVC enumerator is an int */' +
                           newline + defines + text[match.end():]).encode())
    unit = destination / table.name
    shutil.copy2(table, unit)
    # clang-cl looks for a quoted include in the directory of the includer first: agx_builder.h brought its own
    # agx_opcodes.h, with the enum, into every unit that includes it
    shutil.copy2(table.parent / 'agx_builder.h', destination)
    provenance = {'baseline_header': str(header), 'header_before_sha256': sha256(header),
                  'header_after_sha256': sha256(projected), 'table': str(table),
                  'table_sha256': sha256(unit), 'flags': len(flags)}
    return unit, destination, provenance


def prepare_parallel_copy_source(source, out):
    """EXP1230: dwm.exe overflowed a worker thread's stack in the UMD; the
    parallel-copy lowering kept 64 KB of per-register state on the stack of
    whatever thread compiles a shader. Keep it on the heap."""
    original = source.read_bytes()
    pairs = [(b'   struct copy_ctx _ctx = {.entry_count = num_copies};\n'
              b'   struct copy_ctx *ctx = &_ctx;\n',
              b'   struct copy_ctx *ctx = calloc(1, sizeof(*ctx));\n'
              b'   ctx->entry_count = num_copies;\n'),
             (b'   free(copies2);\n}\n\nvoid\nagx_emit_parallel_copies(',
              b'   free(ctx);\n   free(copies2);\n}\n\nvoid\nagx_emit_parallel_copies(')]
    text = original
    for anchor, replacement in pairs:
        for ending in (b'\n', b'\r\n'):
            a = anchor.replace(b'\n', ending)
            if text.count(a) == 1:
                text = text.replace(a, replacement.replace(b'\n', ending), 1)
                break
        else:
            raise RuntimeError('Ambiguous pinned parallel-copy anchor: ' + str(source))
    destination = out / 'compiler-evidence' / source.name
    destination.parent.mkdir(parents=True, exist_ok=True)
    for header in sorted(source.parent.glob('*.h')):
        target = destination.parent / header.name
        if not target.exists():
            shutil.copy2(header, target)
    destination.write_bytes(text)
    return destination, {'baseline': str(source), 'before_sha256': hashlib.sha256(original).hexdigest(),
                         'selected': str(destination), 'after_sha256': sha256(destination)}


# EXP1848: enum bit-fields of agx_compiler.h whose enumerators exceed the
# signed range of the field width (enum, field, width). The pinned compiler
# evidence already declares size and type unsigned (EXP1466 core353); dim,
# gather and interpolation remained enums.
SIGNED_ENUM_BITFIELDS = (
    ('agx_size', 'size', 2),
    ('agx_index_type', 'type', 3),
    ('agx_dim', 'dim', 4),
    ('agx_gather', 'gather', 3),
    ('agx_interpolation', 'interpolation', 2),
)


def prepare_unsigned_bitfield_header(units, out):
    """EXP1848: clang-cl follows the MSVC ABI, where an enum bit-field is a
    signed int: AGX_GATHER_B (0b101) in agx_instr's 3-bit gather field reads
    back as -3, so agx_pack's (I->gather << 23) also set bits 26-31 and every
    GatherBlue/GatherAlpha returned zero (C42J/C42M/C42N on RGB10/RGBA8/
    RGBA16F); AGX_SIZE_64, AGX_INDEX_REGISTER/UNDEF and AGX_DIM_2D_MS_ARRAY
    are truncated the same way. Project agx_compiler.h with unsigned bit-fields
    (same width and storage unit, so the struct layout is unchanged) and
    compile every compiler unit beside the projection."""
    homes = {p.parent for p in units if (p.parent / 'agx_compiler.h').exists()}
    originals = sorted({(home / 'agx_compiler.h') for home in homes})
    if not originals:
        raise RuntimeError('agx_compiler.h not found beside the compiler units')
    baseline = originals[0]
    if any(o.read_bytes() != baseline.read_bytes() for o in originals[1:]):
        raise RuntimeError('Diverging agx_compiler.h copies: ' + ', '.join(map(str, originals)))
    text = baseline.read_bytes().decode()
    replaced = []
    for enum, field, width in SIGNED_ENUM_BITFIELDS:
        pattern = re.compile(r'enum %s(\s+)%s(\s*):(\s*)%d;' % (enum, field, width))
        matches = pattern.findall(text)
        if len(matches) > 1:
            raise RuntimeError('Ambiguous enum bit-field anchor: enum %s %s' % (enum, field))
        if matches:
            text = pattern.sub(lambda m: 'unsigned %s%s:%s%d; /* enum %s */' % (
                field, m.group(2), m.group(3), width, enum), text)
            replaced.append(field)
    leftover = [f for e, f, w in SIGNED_ENUM_BITFIELDS
                if re.search(r'enum %s\s+%s\s*:\s*%d;' % (e, f, w), text)]
    if leftover or not re.search(r'unsigned gather\s*:\s*3;', text):
        raise RuntimeError('Signed enum bit-fields remain: ' + ', '.join(leftover or ['gather']))
    destination = out / 'compiler-evidence'
    destination.mkdir(parents=True, exist_ok=True)
    for header in sorted(baseline.parent.glob('*.h')):
        target = destination / header.name
        if not target.exists():
            shutil.copy2(header, target)
    projected = destination / 'agx_compiler.h'
    projected.write_bytes(text.encode())
    relocated = []
    for unit in units:
        if unit.parent in homes and unit.parent != destination:
            target = destination / unit.name
            if not target.exists():
                shutil.copy2(unit, target)
            relocated.append(target)
        else:
            relocated.append(unit)
    provenance = {'baseline': str(baseline), 'before_sha256': sha256(baseline),
                  'after_sha256': sha256(projected), 'fields': replaced,
                  'relocated': sorted(str(p) for p, q in zip(relocated, units) if p != q)}
    return relocated, destination, provenance


def refuse_signed_enum_bitfields(project, native, evidence, mesa, generated):
    """No enum bit-field that reaches this build may lose a value under the
    MSVC ABI: of the compiler sources beside the projected header, the prepared
    native tree, the Mesa headers and sources of the pinned libraries, and the
    project's own code. A repair is an unsigned bit-field of the same width
    (SIGNED_ENUM_BITFIELDS, build-native-asahi-state.py for agx_linker.h,
    project-shader-info-abi.py). An enumerator that cannot be evaluated refuses."""
    script = Path(__file__).with_name('enum_bitfield_scan.py')
    spec = importlib.util.spec_from_file_location('enum_bitfield_scan', script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)

    def superseded(path):
        # the evidence directory replaces the compiler; Vulkan is not in this
        # build; windows-overlay holds inputs and probes of older compilers
        name = path.as_posix()
        return (evidence not in path.parents and '/asahi/compiler/' in name) or '/asahi/vulkan/' in name or \
            '/windows-overlay/' in name
    roots = [evidence, native / 'src', project / 'drivers/apple-agx/mesa', project / 'drivers/apple-agx/shared',
             project / 'drivers/apple-agx/d3d12', *generated]
    roots += [mesa / 'src' / name for name in ('compiler', 'util', 'poly', 'mesa', 'gallium/include',
                                               'gallium/auxiliary', 'gallium/frontends/wgl')]
    found = module.scan([root for root in roots if root.exists()], superseded)
    bad = [entry for entry in found if module.overflows(entry)]
    if bad:
        raise RuntimeError('Signed enum bit-fields lose values under the MSVC ABI: ' +
                           '; '.join('%s: %s %s:%s (largest %s)' % entry for entry in bad))
    if not found:
        raise RuntimeError('Enum bit-field scan found nothing at all')
    return {'script_sha256': sha256(script), 'checked': len(found)}


def prepare_latency_schedule(units, include):
    """RC96: project agx_compiler.h, agx_pressure_schedule.c and agx_compile.c
    in the compiler-evidence directory (APPLE_AGX_LATENCY_SCHED=0 restores the
    pinned compiler at run time). Both units must be ones the closure
    compiles from that directory."""
    script = Path(__file__).with_name('native-asahi-latency-schedule.py')
    spec = importlib.util.spec_from_file_location('native_latency_schedule', script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    names = {p.name: p for p in units}
    for name in ('agx_pressure_schedule.c', 'agx_compile.c', 'agx_register_allocate.c', 'agx_insert_waits.c',
                 'agx_opt_promote_constants.c', 'agx_opt_jmp_none.c', 'agx_spill.c', 'agx_nir_lower_texture.c',
                 'agx_validate.c', 'agx_pack.c'):
        if names.get(name) != include / name:
            raise RuntimeError('RC96 latency schedule: ' + name + ' is not compiled beside the projected header')
    hashes = module.project_directory(include)
    return {'script': str(script), 'script_sha256': sha256(script),
            'files': {name: {'before_sha256': b, 'after_sha256': a} for name, (b, a) in hashes.items()}}


def prepare_nir_order(mesa, out):
    """TO1: two NIR passes with a total order. Their objects go into native_runtime.lib, which the link searches before
    libnir; only the asahi compiler calls them, so libnir's own members are never pulled in."""
    script = Path(__file__).with_name('native-asahi-latency-schedule.py')
    spec = importlib.util.spec_from_file_location('native_latency_schedule_nir', script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    hashes = module.project_nir_files(mesa, out / 'nir-order')
    return list(hashes), {p.name: {'before_sha256': b, 'after_sha256': a} for p, (b, a) in hashes.items()}


def compile_command(compiler, flags, includes, source, obj):
    command = [compiler, *flags, *('/I' + str(p) for p in includes),
               '/c', source, '/Fo' + str(obj)]
    return command, sha256(source)


def archive_response(objects):
    return '\n'.join(subprocess.list2cmdline([str(p)]) for p in objects) + '\n'


def write_props(path, architecture, native, library, dependencies, gpuva, provenance=None, dxil=False):
    namespace = 'http://schemas.microsoft.com/developer/msbuild/2003'
    ET.register_namespace('', namespace)
    tag = lambda name: '{' + namespace + '}' + name
    project = ET.Element(tag('Project'))
    group = ET.SubElement(project, tag('PropertyGroup'))
    for key, value in {'NativeRuntimeArchitecture': architecture,
                       'NativeRuntimeGpuva': 'true' if gpuva else 'false',
                       'NativeRuntimeNativeSource': str(native),
                       'NativeRuntimeLibrary': str(library),
                       **(provenance or {})}.items():
        ET.SubElement(group, tag(key)).text = value
    definitions = ET.SubElement(project, tag('ItemDefinitionGroup'))
    if dxil:
        # C44: the runtime carries the DXIL frontend (agx_dxil_to_nir)
        ET.SubElement(ET.SubElement(definitions, tag('ClCompile')), tag('PreprocessorDefinitions')).text = \
            'APPLE_AGX_D3D12_DXIL=1;%(PreprocessorDefinitions)'
    link = ET.SubElement(definitions, tag('Link'))
    ET.SubElement(link, tag('AdditionalDependencies')).text = ';'.join(
        [str(library), *map(str, dependencies), 'synchronization.lib',
         'advapi32.lib', 'user32.lib', '%(AdditionalDependencies)'])
    target = ET.SubElement(project, tag('Target'), {
        'Name': 'ValidateNativeRuntimeArchitecture', 'BeforeTargets': 'PrepareForBuild'})
    ET.SubElement(target, tag('Error'), {
        'Condition': "('$(Platform)' == 'ARM64' and '$(NativeRuntimeArchitecture)' != 'arm64') or "
                     "('$(Platform)' == 'x64' and '$(NativeRuntimeArchitecture)' != 'x64')",
        'Text': 'Native runtime library architecture does not match the executable.'})
    ET.SubElement(target, tag('Error'), {
        'Condition': "'$(EnableGpuvaWinsys)' == 'true' and '$(NativeRuntimeGpuva)' != 'true'",
        'Text': 'GPUVA UMD requires a GPUVA native runtime archive.'})
    ET.indent(project)
    ET.ElementTree(project).write(path, encoding='utf-8', xml_declaration=True)


def main():
    global MESA
    parser = argparse.ArgumentParser()
    parser.add_argument('--project', required=True, type=Path)
    parser.add_argument('--architecture', choices=('x64', 'arm64', 'x86'), default='x64')
    parser.add_argument('--native-source', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--gpuva', action='store_true')
    parser.add_argument('--source-manifest', type=Path)
    # EXP1182: a Mesa build other than nir-<architecture> (e.g. b_ndebug=true).
    parser.add_argument('--mesa-build', type=Path)
    parser.add_argument('--mesa-source', type=Path, help='One complete pristine-derived Mesa source projection')
    # The build-full-asahi.py evidence of that Mesa build (pinned library hashes).
    parser.add_argument('--compiler-evidence', type=Path)
    args = parser.parse_args()
    MESA = args.mesa_source or MESA
    if args.mesa_source and (args.mesa_build is None or args.compiler_evidence is None):
        parser.error('--mesa-source requires explicit fresh --mesa-build and --compiler-evidence')
    if args.gpuva and args.source_manifest is None:
        parser.error('--gpuva requires --source-manifest')
    out = args.output
    out.mkdir(exist_ok=False)
    native = args.native_source
    build = args.mesa_build or ROOT / ('nir-' + args.architecture)
    evidence = args.compiler_evidence or COMPILER_EVIDENCE[args.architecture]
    if args.mesa_source:
        source_identity = {
            'mesa_source': str(MESA.resolve()), 'mesa_build': str(build.resolve()),
            'shader_info_sha256': sha256(MESA / 'src/compiler/shader_info.h')}
        for receipt in (build / 'source-root.json', native / 'source-root.json', evidence / 'source-root.json'):
            # roots compare resolved: a receipt may name them by an alias (the builder root's 8.3 form)
            received = json.loads(receipt.read_text(encoding='utf-8-sig'))
            for root in ('mesa_source', 'mesa_build'):
                if root in received:
                    received[root] = str(Path(received[root]).resolve())
            if received != source_identity:
                raise RuntimeError('Mesa source/build/header identity mismatch: ' + str(receipt))
        (out / 'source-root.json').write_text(json.dumps(source_identity, indent=2) + '\n')
    manifest = {'architecture': args.architecture, 'project': str(args.project),
                'native_source': str(native), 'compiler_evidence': str(evidence),
                'scope': 'Real native runtime/compiler archive; executable link and execution required',
                'native_draw_executed': False, 'hardware': 'NOT_RUN',
                'inputs': [], 'units': [], 'libraries': [], 'exit': None}
    if args.source_manifest:
        source_manifest = json.loads(args.source_manifest.read_text(encoding='utf-8-sig'))
        indexed = {item['path']: item['sha256'] for item in source_manifest['files']}
        for name in ('build-asahi-runtime-closure.py', 'build-native-asahi-state.py'):
            relative = 'drivers/apple-agx/mesa/scripts/' + name
            if sha256(args.project / relative) != indexed[relative]:
                raise RuntimeError('Native builder differs from package source: ' + relative)
        manifest['source_commit'] = source_manifest['repository_commit']
        manifest['source_manifest_sha256'] = sha256(args.source_manifest)
        prepared_path = native / 'result.json'
        prepared = json.loads(prepared_path.read_text(encoding='utf-8-sig'))
        if prepared.get('exit') != 0 or not prepared.get('prepared_only') or not prepared.get('gpuva'):
            raise RuntimeError('Native source projection receipt is not GPUVA prepare-only')
        manifest['prepared_result_sha256'] = sha256(prepared_path)

    def save():
        (out / 'result.json').write_text(json.dumps(manifest, indent=2) + '\n')

    def record(path, expected=None, kind='source'):
        actual = sha256(path)
        entry = {'path': str(path), 'sha256': actual, 'kind': kind}
        if expected is not None:
            entry['expected_sha256'] = expected
        manifest['inputs'].append(entry)
        if expected is not None and actual != expected:
            raise RuntimeError('Pinned input hash mismatch: ' + str(path))
        return actual

    def run(name, command):
        entry = {'name': name, 'argv': list(map(str, command))}
        manifest['units'].append(entry)
        save()
        result = subprocess.run(entry['argv'], cwd=build, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / (name + '.log')).write_bytes(result.stdout)
        entry['exit'] = result.returncode
        save()
        if result.returncode:
            manifest['first_failure'] = name
            print('FIRST_RUNTIME_FAILURE=' + name + ' EVIDENCE=' + str(out), flush=True)
            print(result.stdout.decode(errors='replace')[-5000:])
            raise RuntimeError('Native compilation/archive failed: ' + name)

    try:
        # Require the one prepared source tree rather than quietly reconstructing
        # a different set of platform headers or ignoring a failed projection.
        native_result = json.loads((native / 'result.json').read_text())
        if native_result.get('architecture') != args.architecture or native_result.get('exit') != 0:
            raise RuntimeError('Prepared native source architecture/result mismatch')
        if bool(native_result.get('gpuva', False)) != args.gpuva:
            raise RuntimeError('Prepared native source GPUVA profile mismatch')
        record(native / 'result.json', kind='native-projection-result')
        record(native / 'inputs.json', kind='native-projection-manifest')
        native_inputs = json.loads((native / 'inputs.json').read_text())
        overlays = native_inputs.get('overlays', {})
        if not overlays:
            raise RuntimeError('Prepared native source has no projection identity')
        for relative, entry in overlays.items():
            path = native / relative
            expected = (entry.get('final_sha256') or entry.get('after_state_capture') or entry.get('after') or
                        entry.get('sha256'))
            if expected and path.is_file():
                record(path, expected, 'native-projection')
        # Record the prepared tree's complete source/header inputs,
        # including generated graph includes not present in original Mesa.
        for subdir in ('src/asahi', 'src/gallium/drivers/asahi', 'include/drm-uapi'):
            for path in sorted((native / subdir).rglob('*')):
                if path.is_file():
                    record(path, kind='native-tree')
        saved_inputs = json.loads((evidence / 'inputs.json').read_text())
        saved_artifacts = json.loads((evidence / 'artifacts.json').read_text())
        saved_results = json.loads((evidence / 'result.json').read_text())
        if not saved_results or any(r.get('exit') != 0 for r in saved_results):
            raise RuntimeError('Compiler evidence is not a passing pinned result')
        for name in ('inputs.json', 'artifacts.json', 'result.json'):
            record(evidence / name, kind='compiler-evidence')
        compiler_names = meson_sources(MESA / 'src/asahi/compiler/meson.build', 'libasahi_agx_files')
        if len(compiler_names) != 40:
            raise RuntimeError('Pinned compiler graph is not the proven 40 units')
        expected_names = set(compiler_names) | {'agx_opcodes.c', 'agx_nir_algebraic.c',
                                               'agx2_disasm.c', 'libagx.cpp'}
        compiler_units = []
        for name, expected in saved_inputs.items():
            source = Path(name)
            if source.name == 'agx_shader_fixture.c':
                continue
            if source.name not in expected_names:
                raise RuntimeError('Unexpected compiler evidence unit: ' + name)
            record(source, expected, 'proven-compiler-source')
            compiler_units.append(source)
        if len(compiler_units) != 44 or {p.name for p in compiler_units} != expected_names:
            raise RuntimeError('Nonfixture compiler closure is incomplete')
        compile_matches = [p for p in compiler_units if p.name == 'agx_compile.c']
        if len(compile_matches) != 1:
            raise RuntimeError('Ambiguous compiler evidence agx_compile.c selection')
        selected_compile, transform = prepare_compiler_selftest_source(compile_matches[0], out)
        manifest['compiler_selftest_transform'] = transform
        compiler_units = [selected_compile if p == compile_matches[0] else p for p in compiler_units]
        copy_matches = [p for p in compiler_units if p.name == 'agx_lower_parallel_copy.c']
        if len(copy_matches) != 1:
            raise RuntimeError('Ambiguous compiler evidence agx_lower_parallel_copy.c selection')
        selected_copy, copy_transform = prepare_parallel_copy_source(copy_matches[0], out)
        manifest['compiler_parallel_copy_transform'] = copy_transform
        compiler_units = [selected_copy if p == copy_matches[0] else p for p in compiler_units]
        table_matches = [p for p in compiler_units if p.name == 'agx_opcodes.c']
        if len(table_matches) != 1:
            raise RuntimeError('Ambiguous compiler evidence agx_opcodes.c selection')
        selected_table, opcode_include, opcode_transform = prepare_opcode_flags_source(
            table_matches[0], out)
        manifest['compiler_opcode_flags_transform'] = opcode_transform
        compiler_units = [selected_table if p == table_matches[0] else p for p in compiler_units]
        compiler_units, bitfield_include, bitfield_transform = prepare_unsigned_bitfield_header(
            compiler_units, out)
        manifest['compiler_unsigned_bitfield_transform'] = bitfield_transform
        # RC96: latency-aware scheduling, on the units and header just placed
        # side by side (native-asahi-latency-schedule.py)
        manifest['compiler_latency_schedule_transform'] = prepare_latency_schedule(
            compiler_units, bitfield_include)
        manifest['enum_bitfields'] = refuse_signed_enum_bitfields(
            args.project, native, bitfield_include, MESA,
            [build / 'src/util/format', GENERATED / 'src/asahi/compiler', OWNER_GENERATED / 'src'])
        libraries = []
        for relative in LIBRARIES:
            library = build / relative
            expected = saved_artifacts.get(str(library))
            if not expected:
                raise RuntimeError('No pinned library hash: ' + str(library))
            actual = record(library, expected, 'compiler-library')
            manifest['libraries'].append({'path': str(library), 'sha256': actual})
            libraries.append(library)
        dxil = args.architecture in DXIL_SPIRV_BUILD
        if dxil:
            # libvtn of the same Mesa build as libnir (EXP1857: the nir-arm64
            # cache's assertion-enabled libvtn left nir_validate_* unresolved
            # against the NDEBUG libnir)
            for library in ([build / 'src/compiler/spirv/libvtn.a'] +
                            [DXIL_SPIRV_BUILD[args.architecture] / name for name in DXIL_SPIRV_LIBRARIES]):
                actual = record(library, kind='c44-dxil-library')
                manifest['libraries'].append({'path': str(library), 'sha256': actual})
                libraries.append(library)

        command_file = build / 'compile_commands.json'
        record(command_file, kind='pinned-build-commands')
        commands = json.loads(command_file.read_text())
        c_entry = next(c for c in commands if c['file'].replace('\\', '/').endswith('/nir.c'))
        cpp_entry = next(c for c in commands if c['file'].replace('\\', '/').endswith('/gtest-all.cc'))
        c_flags = compiler_flags(c_entry, args.architecture)
        cpp_flags = compiler_flags(cpp_entry, args.architecture)
        windows_crt_aliases = ['/Daccess=_access', '/Dunlink=_unlink',
                               '/Dstrdup=_strdup', '/Dstricmp=_stricmp']
        c_flags += windows_crt_aliases
        cpp_flags += windows_crt_aliases
        if args.gpuva:
            c_flags.append('/DAPPLE_AGX_GPUVA_WINSYS=1')
            cpp_flags.append('/DAPPLE_AGX_GPUVA_WINSYS=1')
        # K48 transplant (agx_win32_shader_replace.h): diagnostic builds only,
        # never set by the standing recipe (tools/agx_diag_absent.py)
        if os.environ.get('AppleAgxDiagShaderReplace') == 'true':
            c_flags.append('/DAPPLE_AGX_D3D12_SHADER_REPLACE_BUILD=1')
            cpp_flags.append('/DAPPLE_AGX_D3D12_SHADER_REPLACE_BUILD=1')
        toolchain = Path(r'C:\VS2022Community\VC\Tools\MSVC\14.44.35207')
        sdk = Path(r'C:\Program Files (x86)\Windows Kits\10')
        env = os.environ.copy()
        env['INCLUDE'] = ';'.join(map(str, [toolchain / 'include',
            sdk / 'Include/10.0.26100.0/ucrt', sdk / 'Include/10.0.26100.0/um',
            sdk / 'Include/10.0.26100.0/shared']))
        env['LIB'] = ';'.join(map(str, [toolchain / ('lib/' + args.architecture),
            sdk / ('Lib/10.0.26100.0/ucrt/' + args.architecture),
            sdk / ('Lib/10.0.26100.0/um/' + args.architecture)]))
        env['PATH'] = str(toolchain / ('bin/Hostx64/' + args.architecture)) + os.pathsep + env['PATH']
        geometry = MESA / 'src/poly/geometry.h'
        record(geometry, kind='native-primary-type-source')
        geometry_output = native / 'src/poly/geometry.h'
        geometry_output.parent.mkdir(parents=True, exist_ok=True)
        geometry_text = geometry.read_text()
        # Native CPU helper code uses the Linux uint alias (unsigned 32-bit).
        # Keep every shared data field/static assertion and project that alias
        # explicitly for Windows; generated GPU helper binaries are unchanged.
        geometry_output.write_text(geometry_text.replace('#pragma once',
            '#pragma once\n#ifdef _WIN32\ntypedef uint32_t uint;\n#endif', 1))
        record(geometry_output, kind='native-windows-type-projection')
        includes = [native / 'include', native / 'src', native / 'src/asahi', native / 'src/asahi/lib',
                    native / 'src/asahi/layout', native / 'src/asahi/compiler',
                    native / 'src/asahi/libagx', native / 'src/gallium/drivers/asahi',
                    args.project / 'drivers/apple-agx/mesa/winsys',
                    args.project / 'drivers/apple-agx/mesa/dxbc',
                    args.project / 'drivers/apple-agx/mesa/d3d11',
                    args.project / 'drivers/apple-agx/shared/include',
                    (BUILDER / r'AD04-uatomic\include'),
                    evidence / 'src', evidence / 'src/asahi/compiler',
                    build / 'src', build / 'include', build / 'src/compiler',
                    build / 'src/compiler/nir', MESA / 'include', MESA / 'src',
                    MESA / 'include/winddk',
                    MESA / 'src/gallium/include', MESA / 'src/gallium/auxiliary',
                    MESA / 'src/gallium/auxiliary/driver_trace',
                    MESA / 'src/gallium/auxiliary/util',
                    MESA / 'src/compiler', MESA / 'src/compiler/nir',
                    GENERATED / 'src/asahi/compiler', GENERATED / 'src/asahi/libagx',
                    OWNER_GENERATED / 'src', OWNER_GENERATED / 'src/asahi/genxml',
                    OWNER_GENERATED / 'src/asahi/lib', MESA / 'src/asahi/isa',
                    MESA / 'src/poly', MESA / 'src/poly/nir']
        includes.insert(0, opcode_include)
        # the compiler units include the projected agx_compiler.h beside them; native
        # units keep their own projected headers (no global include, EXP1849)
        del bitfield_include
        manifest['compiler'] = {'path': str(CLANG / 'clang-cl.exe'),
                                'sha256': record(CLANG / 'clang-cl.exe', kind='toolchain'),
                                'c_flags': c_flags, 'cpp_flags': cpp_flags,
                                'includes': list(map(str, includes))}
        trace_generated = out / 'generated-trace'
        trace_generated.mkdir()
        trace_generator = MESA / 'src/gallium/auxiliary/driver_trace/enums2names.py'
        trace_inputs = [MESA / 'src/gallium/include/pipe/p_defines.h',
                        MESA / 'src/gallium/include/pipe/p_video_enums.h',
                        MESA / 'src/util/blend.h']
        for path in [trace_generator, *trace_inputs]:
            record(path, kind='native-meson-generated-input')
        trace_c = trace_generated / 'tr_util.c'
        trace_h = trace_generated / 'tr_util.h'
        generated_result = subprocess.run(
            [sys.executable, trace_generator, *trace_inputs,
             '-C', trace_c, '-H', trace_h], stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT)
        (out / 'tr-util-generate.log').write_bytes(generated_result.stdout)
        if generated_result.returncode:
            raise RuntimeError('Pinned tr_util generation failed')
        record(trace_c, kind='native-meson-generated-source')
        record(trace_h, kind='native-meson-generated-header')
        includes.append(trace_generated)
        indices_generator = MESA / 'src/gallium/auxiliary/indices/u_indices_gen.py'
        record(indices_generator, kind='native-meson-generated-input')
        indices_c = trace_generated / 'u_indices_gen.c'
        indices_result = subprocess.run(
            [sys.executable, indices_generator, indices_c],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / 'u-indices-generate.log').write_bytes(indices_result.stdout)
        if indices_result.returncode:
            raise RuntimeError('Pinned u_indices generation failed')
        record(indices_c, kind='native-meson-generated-source')
        runtime = []
        for relative, variable in [('src/gallium/drivers/asahi', 'files_asahi'),
                                   ('src/asahi/lib', 'libasahi_lib_files'),
                                   ('src/asahi/layout', 'libasahi_layout_files')]:
            meson = MESA / relative / 'meson.build'
            record(meson, kind='native-meson-graph')
            for name in meson_sources(meson, variable):
                if ((relative == 'src/asahi/lib' and name in OS_UNITS) or
                    (relative == 'src/gallium/drivers/asahi' and name in OS_GALLIUM_UNITS)):
                    continue
                runtime.append(native / relative / name)
        runtime.append(native / 'src/asahi/lib/agx_win32_device_key.c')
        runtime += [args.project / 'drivers/apple-agx/mesa/winsys' / name
                    for name in (GPUVA_BRIDGES if args.gpuva else BRIDGES)]
        runtime += [native / 'src/gallium/frontends/d3d10umd' / name
                    for name in FRONTEND_CPP + FRONTEND_C]
        runtime += [args.project / 'drivers/apple-agx/mesa/dxbc' / name for name in DXBC_C]
        if dxil:
            runtime += [args.project / 'drivers/apple-agx/mesa/dxil' / name for name in DXIL_UNITS]
        runtime += [args.project / 'drivers/apple-agx/mesa/d3d11' / name for name in D3D11_CPP]
        generated_c = OWNER_GENERATED / 'src/asahi/lib/libagx_shaders.c'
        record(generated_c, kind='native-generated-source')
        # Quoted includes must resolve beside the accepted projected header,
        # not beside the unprojected generated Windows input.
        projected_c = native / 'src/asahi/lib/libagx_shaders.c'
        shutil.copy2(generated_c, projected_c)
        if args.gpuva:
            stream_script = args.project / 'drivers/apple-agx/mesa/scripts/native-asahi-indirect-stream.py'
            stream_spec = importlib.util.spec_from_file_location('native_indirect_stream', stream_script)
            stream_module = importlib.util.module_from_spec(stream_spec)
            stream_spec.loader.exec_module(stream_module)
            projected_c.write_text(stream_module.project_library_c(projected_c.read_text(), args.project))
            timestamp_script = args.project / 'drivers/apple-agx/mesa/scripts/native-asahi-query-timestamp.py'
            timestamp_spec = importlib.util.spec_from_file_location('native_query_timestamp', timestamp_script)
            timestamp_module = importlib.util.module_from_spec(timestamp_spec)
            timestamp_spec.loader.exec_module(timestamp_module)
            projected_c.write_text(timestamp_module.project_library_c(projected_c.read_text(), args.project))
            query_ia_script = args.project / 'drivers/apple-agx/mesa/scripts/native-asahi-query-ia.py'
            query_ia_spec = importlib.util.spec_from_file_location('native_query_ia', query_ia_script)
            query_ia_module = importlib.util.module_from_spec(query_ia_spec)
            query_ia_spec.loader.exec_module(query_ia_module)
            projected_c.write_text(query_ia_module.project_library_c(projected_c.read_text(), args.project))
            level_tile_script = args.project / 'drivers/apple-agx/mesa/scripts/native-asahi-level-tile.py'
            level_tile_spec = importlib.util.spec_from_file_location('native_level_tile', level_tile_script)
            level_tile_module = importlib.util.module_from_spec(level_tile_spec)
            level_tile_spec.loader.exec_module(level_tile_module)
            projected_c.write_text(level_tile_module.project_library_c(projected_c.read_text(), args.project))
        runtime.append(projected_c)
        runtime += [MESA / 'src/gallium/auxiliary' / name for name in AUX_UNITS]
        # Actual executable link, run native-lifecycle-20260913g, names these
        # normal Gallium/TGSI utility definitions. Keep their primary sources.
        for relative in ('util/u_screen.c','util/u_sample_positions.c','util/u_sampler.c',
                         'util/u_dump_state.c','util/u_dump_defines.c','util/u_texture.c',
                         'util/u_simple_shaders.c','util/u_gen_mipmap.c',
                         'util/u_vbuf.c','cso_cache/cso_context.c',
                         'indices/u_primconvert.c','translate/translate.c',
                         'translate/translate_cache.c',
                         'translate/translate_generic.c','translate/translate_sse.c',
                         'rtasm/rtasm_execmem.c','rtasm/rtasm_x86sse.c'):
            runtime.append(MESA / 'src/gallium/auxiliary' / relative)
        runtime.append(native / 'src/gallium/auxiliary/nir/tgsi_to_nir.c')
        runtime += [MESA / 'src/gallium/auxiliary/driver_trace' / name
                    for name in ('tr_context.c','tr_dump.c','tr_dump_state.c',
                                 'tr_screen.c','tr_texture.c','tr_video.c')]
        runtime.append(trace_c)
        runtime.append(indices_c)
        for relative in ('tgsi/tgsi_build.c','tgsi/tgsi_parse.c','tgsi/tgsi_scan.c',
                         'tgsi/tgsi_info.c','tgsi/tgsi_util.c','tgsi/tgsi_ureg.c',
                         'tgsi/tgsi_dump.c','tgsi/tgsi_text.c','tgsi/tgsi_strings.c',
                         'tgsi/tgsi_iterate.c','tgsi/tgsi_sanity.c','util/u_bitmask.c','cso_cache/cso_hash.c','cso_cache/cso_cache.c'):
            runtime.append(MESA / 'src/gallium/auxiliary' / relative)
        nir_units, manifest['nir_order_transform'] = prepare_nir_order(MESA, out)
        runtime += nir_units
        runtime.append(OWNER_GENERATED / 'src/poly/cl/libpoly.cpp')
        # The real prior agx_state link names poly_nir_lower_{gs,tcs,tes,vs}
        # and poly_tcs_* from these actual primary implementation units.
        poly_meson = MESA / 'src/poly/nir/meson.build'
        record(poly_meson, kind='native-meson-graph')
        runtime += [MESA / 'src/poly/nir' / name
                    for name in meson_sources(poly_meson, 'libpoly_nir_files')]
        manifest['excluded_os_units'] = sorted(OS_UNITS | OS_GALLIUM_UNITS)
        manifest['excluded_fixture_units'] = ['agx_shader_fixture.c', 'native_pipeline_contract.c',
            'native_batch_encoder_contract.c', 'agx_win32_asahi_pool_test.c',
            'agx_win32_asahi_pipeline_test.c', 'agx_win32_reloc_capture_test.c']
        units = [('native', source) for source in runtime] + [('compiler', source) for source in compiler_units]
        objects = []
        object_dir = out / 'objects'
        object_dir.mkdir()
        for number, (group, source) in enumerate(units):
            source_hash = record(source)
            if args.source_manifest and source.name == 'Resource.cpp' and 'frontends/d3d10umd' in source.as_posix():
                expected_resource = prepared['overlays']['src/gallium/frontends/d3d10umd/Resource.cpp']['final_sha256']
                if source_hash != expected_resource:
                    raise RuntimeError('Projected Resource.cpp changed after preparation')
                manifest['resource_source'] = {'path': str(source), 'sha256': source_hash}
            name = '%03d-%s-%s' % (number, group, source.stem)
            obj = object_dir / (name + '.obj')
            flags = cpp_flags if source.suffix in ('.cpp', '.cc') else c_flags
            # Actual-body test exports live in agx_state; no duplicate fixture
            # definition is included in this archive or its dependency list.
            exports = ['/DAGX_WIN32_NATIVE_PIPELINE_TEST=1'] if source.name == 'agx_state.c' else []
            # the D3D11 table shares the frontend's headers and must see them alike
            if 'frontends/d3d10umd' in source.as_posix() or 'mesa/d3d11/' in source.as_posix():
                exports.append('/DADMISSION_UMD_PIPE_FACTORY_TEST=1')
            unit_includes = includes
            if 'mesa/dxil/' in source.as_posix():
                # dxil_spirv_c.h, the frontend's own headers and nir_spirv.h's directory
                unit_includes = includes + [args.project / 'drivers/apple-agx/mesa/dxil', DXIL_SPIRV_SOURCE,
                                            MESA / 'src/compiler/spirv']
            command, command_hash = compile_command(CLANG / 'clang-cl.exe',
                [*flags, *exports], unit_includes, source, obj)
            if command_hash != source_hash:
                raise RuntimeError('Compiler source changed during command construction: ' + str(source))
            run(name, command)
            manifest['units'][-1].update(source_sha256=source_hash, object=str(obj), object_sha256=sha256(obj))
            objects.append(obj)
        library = out / 'native_runtime.lib'
        response = out / 'archive.rsp'
        response.write_text(archive_response(objects))
        run('archive', [CLANG / 'llvm-lib.exe', '/nologo', '/out:' + str(library), '@' + str(response)])
        manifest['library'] = {'path': str(library), 'sha256': sha256(library)}
        provenance = None
        if args.source_manifest:
            provenance = {'NativeRuntimeSourceCommit': manifest['source_commit'],
                          'NativeRuntimeSourceManifestSha256': manifest['source_manifest_sha256'],
                          'NativeRuntimeLibrarySha256': manifest['library']['sha256']}
        write_props(out / 'NativeRuntime.props', args.architecture, native, library, libraries, args.gpuva, provenance, dxil)
        manifest['props'] = {'path': str(out / 'NativeRuntime.props'), 'sha256': sha256(out / 'NativeRuntime.props')}
        manifest['executable_link'] = 'NOT_RUN'
        manifest['exit'] = 0
        save()
        print('NATIVE_RUNTIME_ARCHIVE_PASS EXECUTABLE_LINK=NOT_RUN EVIDENCE=' + str(out), flush=True)
    except Exception as error:
        manifest['exit'] = 1
        manifest['error'] = str(error)
        save()
        print('RUNTIME_FAILURE=' + str(error) + ' EVIDENCE=' + str(out), flush=True)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
