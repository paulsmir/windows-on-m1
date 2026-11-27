"""B23 D1c static check: no G3 path uses the context-63 window ranges.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
D1c leaves context 63 without leaves under G3: the local-reserve window at
0x1500000000 (segment 2, private pool, backend arena 0x1503800000), the
fixed-input aliases 0x1100020000/0x1100010000 and the overlay shader aliases
0x1100064000/0x110006c000. A G3 job that still names one of them would fault
on the bench.
- Behavioural: the G4-native job a G3 process submits, bound with the real
  builder (process ranges, native objects, firmware copies of the command
  objects) and relocated with the real relocator, writes no address in those
  ranges, either through a relocation or as a raw template word.
- Structural: every source reference to those GPU VA constants and computed
  bases in render-admission and shared is in an allow-list with its class and
  reason. A new reference, or one more of an existing kind, fails until it is
  classified; the class "G3 job/GPU use" has no entry.
"""
from pathlib import Path
import collections
import os
import re
import subprocess
import tempfile
import unittest

from test_b23_user_context_hardening import g3_only

ROOT = Path(__file__).resolve().parents[1]
AGX = ROOT / 'drivers/apple-agx'
SHARED = AGX / 'shared'
RENDER = AGX / 'render-admission'

LOCAL_RESERVE_MAX = 0x40000000  # apple_agx_local_reserve_abi.h
REMOVED = [
    (0x1500000000, LOCAL_RESERVE_MAX),  # context-63 local window
    (0x1100010000, 0x4000),             # fixed input (template object 74)
    (0x1100020000, 0x40000),            # fixed input (template object 73)
    (0x1100064000, 0x4000),             # overlay vertex shader alias
    (0x110006c000, 0x4000),             # overlay fragment shader alias
]

TOKENS = re.compile(
    r'\b(0x15[0-9a-fA-F]{8}|0x11000[12]0000|0x1100064000|0x110006c000'
    r'|ADMISSION_LOCAL_GPU_VA|APPLE_AGX_EXP208_ARENA_GPU_BASE'
    r'|APPLE_AGX_RENDER_TEMPLATE_GPU_BASE|APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE'
    r'|APPLE_AGX_RESIDENCY_GEM_VA_BASE|APPLE_AGX_DEVICE_CONTROL_EXP208_CONTEXT_GPU_VA'
    r'|APPLE_AGX_EXP208_(?:TA|D3)_(?:WORK|SECONDARY)_ROOT|B1_USER_BASE'
    r'|OVERLAY_(?:VERTEX|FRAGMENT)_SHADER_GPU_VA|AdmissionDynamicOverlayShaderAliases'
    r'|OverlayShaderAliases|fixedGpuVa|ADMISSION_CONTEXT63_WINDOW_BYTES'
    r'|APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_FIRST_OBJECT|ArenaGpuAddress|ArenaGpuBase'
    r'|LocalGpuVaBase|AppleAgxLocalReserveBackendOffset)(?:ULL)?\b')

# Classes: N = non-G3 only (#if or runtime-gated off under G3), C = CPU
# bookkeeping (a number the CPU validates, stores or computes a physical
# address from; no G3 job dereferences it), R = template relocation data
# (arena addresses the render build rebinds to firmware copies or process
# VAs before a job runs; see the behavioural test). G (G3 job/GPU use) has no
# entry by construction.
N, C, R = 'non-G3 only', 'CPU bookkeeping', 'template relocation'
ALLOWED = {
    ('render-admission/include/render_backend_image.h', 'ArenaGpuAddress'): (1, R, 'backend image field: arena base handed to the render build'),
    ('render-admission/include/render_dynamic_overlay.h', 'AdmissionDynamicOverlayShaderAliases'): (1, N, 'prototype; aliases are mapped only in the non-G3 context-63 block'),
    ('render-admission/include/render_memory.h', 'LocalGpuVaBase'): (2, C, 'memory contract field (VA assignment of the reserve)'),
    ('render-admission/src/backend_platform_windows.c', 'ArenaGpuAddress'): (7, R, 'arena base passed to the shared builders, which relocate to firmware copies'),
    ('render-admission/src/gpuva_b1_windows.c', '0x15xxxxxxxx'): (1, N, 'B1 diagnostic build only'),
    ('render-admission/src/memory_runtime_windows.c', '0x1100010000'): (1, N, 'fixed-input alias, inside #if !G3 (asserted below)'),
    ('render-admission/src/memory_runtime_windows.c', '0x1100020000'): (1, N, 'fixed-input alias, inside #if !G3 (asserted below)'),
    ('render-admission/src/memory_runtime_windows.c', '0x15xxxxxxxx'): (1, C, 'ADMISSION_LOCAL_GPU_VA definition'),
    ('render-admission/src/memory_runtime_windows.c', 'ADMISSION_CONTEXT63_WINDOW_BYTES'): (3, C, 'D1c window size: 0 under G3, full only in the #else'),
    ('render-admission/src/memory_runtime_windows.c', 'ADMISSION_LOCAL_GPU_VA'): (9, C, 'VA assignment, MarkUatReady/contract, LocalView check, non-G3 qualification'),
    ('render-admission/src/memory_runtime_windows.c', 'APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_FIRST_OBJECT'): (1, N, 'fixed-input alias loop, inside #if !G3'),
    ('render-admission/src/memory_runtime_windows.c', 'AdmissionDynamicOverlayShaderAliases'): (1, N, 'overlay alias mapping, inside #if !G3'),
    ('render-admission/src/memory_runtime_windows.c', 'AppleAgxLocalReserveBackendOffset'): (4, N, 'alias physical addresses, inside #if !G3'),
    ('render-admission/src/memory_runtime_windows.c', 'fixedGpuVa'): (3, N, 'fixed-input alias table, inside #if !G3'),
    ('render-admission/src/render_backend_image.c', 'ArenaGpuAddress'): (9, R, 'backend image arena base, snapshot compare, relocation parameters'),
    ('render-admission/src/render_dynamic_overlay.c', 'AdmissionDynamicOverlayShaderAliases'): (1, N, 'alias table accessor; dynamic DMA exists only for non-VA Win32 contexts, refused under G3 (D1a)'),
    ('render-admission/src/render_dynamic_overlay.c', 'OverlayShaderAliases'): (2, N, 'alias table (dynamic DMA path, refused under G3 by D1a)'),
    ('render-admission/src/render_dynamic_overlay.c', 'OVERLAY_VERTEX_SHADER_GPU_VA'): (4, N, 'definition, alias table, dynamic-job shader location and its check: dynamic DMA records are built only by DxgkDdiRender for Win32-transport non-VA contexts, which D1a refuses under G3'),
    ('render-admission/src/render_dynamic_overlay.c', 'OVERLAY_FRAGMENT_SHADER_GPU_VA'): (4, N, 'definition, alias table, dynamic-job shader location and its check: dynamic DMA records are built only by DxgkDdiRender for Win32-transport non-VA contexts, which D1a refuses under G3'),
    ('render-admission/src/render_dynamic_overlay.c', '0x1100064000'): (1, N, 'overlay shader VA definition'),
    ('render-admission/src/render_dynamic_overlay.c', '0x110006c000'): (1, N, 'overlay shader VA definition'),
    ('render-admission/src/render_memory.c', 'LocalGpuVaBase'): (8, C, 'contract arithmetic: views and partitions as numbers'),
    ('shared/include/apple_agx_backend_memory_bridge.h', '0x15xxxxxxxx'): (1, N, 'legacy GDI bridge base (context-63 GDI path; no G3 GDI command buffers)'),
    ('shared/include/apple_agx_backend_memory_bridge.h', 'APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE'): (1, N, 'legacy GDI bridge base definition'),
    ('shared/include/apple_agx_backend_runtime.h', 'ArenaGpuAddress'): (1, C, 'backend runtime field, validated non-zero'),
    ('shared/include/apple_agx_device_control.h', '0x15xxxxxxxx'): (1, C, 'device-control context VA constant (validation)'),
    ('shared/include/apple_agx_device_control.h', 'APPLE_AGX_DEVICE_CONTROL_EXP208_CONTEXT_GPU_VA'): (1, C, 'definition'),
    ('shared/include/apple_agx_exp208_adapter.h', '0x15xxxxxxxx'): (5, R, 'template arena base and root work-command VAs'),
    ('shared/include/apple_agx_exp208_adapter.h', 'APPLE_AGX_EXP208_ARENA_GPU_BASE'): (1, R, 'definition'),
    ('shared/include/apple_agx_exp208_adapter.h', 'APPLE_AGX_EXP208_D3_SECONDARY_ROOT'): (1, R, 'definition'),
    ('shared/include/apple_agx_exp208_adapter.h', 'APPLE_AGX_EXP208_D3_WORK_ROOT'): (1, R, 'definition'),
    ('shared/include/apple_agx_exp208_adapter.h', 'APPLE_AGX_EXP208_TA_SECONDARY_ROOT'): (1, R, 'definition'),
    ('shared/include/apple_agx_exp208_adapter.h', 'APPLE_AGX_EXP208_TA_WORK_ROOT'): (1, R, 'definition'),
    ('shared/include/apple_agx_exp208_adapter.h', 'ArenaGpuAddress'): (1, R, 'prototype parameter'),
    ('shared/include/apple_agx_exp208_adapter.h', 'ArenaGpuBase'): (1, R, 'manifest field'),
    ('shared/include/apple_agx_exp208_framebuffer.h', 'ArenaGpuAddress'): (2, N, 'legacy context-63 framebuffer/GDI binder prototypes'),
    ('shared/include/apple_agx_exp208_gdi.h', '0x15xxxxxxxx'): (1, N, 'legacy GDI command constant'),
    ('shared/include/apple_agx_exp208_gdi.h', 'ArenaGpuAddress'): (2, N, 'legacy GDI binder prototypes'),
    ('shared/include/apple_agx_local_reserve_abi.h', 'AppleAgxLocalReserveBackendOffset'): (1, C, 'reserve layout arithmetic'),
    ('shared/include/apple_agx_render_provider.h', 'APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE'): (1, C, 'arena offset constant (difference of two bases)'),
    ('shared/include/apple_agx_render_provider.h', 'APPLE_AGX_EXP208_ARENA_GPU_BASE'): (1, C, 'arena offset constant (difference of two bases)'),
    ('shared/include/apple_agx_render_shared_memory.h', 'ArenaGpuAddress'): (3, R, 'builder prototypes'),
    ('shared/include/apple_agx_render_template.h', '0x15xxxxxxxx'): (1, R, 'template arena base'),
    ('shared/include/apple_agx_render_template.h', 'APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_FIRST_OBJECT'): (1, R, 'template layout index'),
    ('shared/include/apple_agx_render_template.h', 'APPLE_AGX_RENDER_TEMPLATE_GPU_BASE'): (1, R, 'definition'),
    ('shared/include/apple_agx_render_template_rebase.h', 'ArenaGpuAddress'): (1, R, 'rebase prototype'),
    ('shared/include/apple_agx_residency.h', '0x15xxxxxxxx'): (1, C, 'residency VA base constant'),
    ('shared/include/apple_agx_residency.h', 'APPLE_AGX_RESIDENCY_GEM_VA_BASE'): (1, C, 'definition'),
    ('shared/src/apple_agx_backend_memory_bridge.c', '0x15xxxxxxxx'): (4, N, 'legacy GDI bridge root check'),
    ('shared/src/apple_agx_backend_memory_bridge.c', 'APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE'): (1, N, 'legacy GDI bridge'),
    ('shared/src/apple_agx_backend_runtime.c', 'ArenaGpuAddress'): (2, C, 'runtime validation'),
    ('shared/src/apple_agx_device_control.c', 'APPLE_AGX_DEVICE_CONTROL_EXP208_CONTEXT_GPU_VA'): (2, C, 'device-control validation'),
    ('shared/src/apple_agx_exp208_adapter.c', 'APPLE_AGX_EXP208_ARENA_GPU_BASE'): (1, R, 'manifest'),
    ('shared/src/apple_agx_exp208_adapter.c', 'APPLE_AGX_EXP208_D3_SECONDARY_ROOT'): (1, R, 'manifest roots'),
    ('shared/src/apple_agx_exp208_adapter.c', 'APPLE_AGX_EXP208_D3_WORK_ROOT'): (1, R, 'manifest roots'),
    ('shared/src/apple_agx_exp208_adapter.c', 'APPLE_AGX_EXP208_TA_SECONDARY_ROOT'): (1, R, 'manifest roots'),
    ('shared/src/apple_agx_exp208_adapter.c', 'APPLE_AGX_EXP208_TA_WORK_ROOT'): (1, R, 'manifest roots'),
    ('shared/src/apple_agx_exp208_adapter.c', 'ArenaGpuAddress'): (8, R, 'job build parameters (relocated)'),
    ('shared/src/apple_agx_exp208_adapter.c', 'ArenaGpuBase'): (1, R, 'manifest'),
    ('shared/src/apple_agx_exp208_framebuffer.c', '0x15xxxxxxxx'): (1, N, 'legacy context-63 framebuffer binder'),
    ('shared/src/apple_agx_exp208_framebuffer.c', 'ArenaGpuAddress'): (13, N, 'legacy context-63 framebuffer binder'),
    ('shared/src/apple_agx_exp208_gdi.c', 'ArenaGpuAddress'): (4, N, 'legacy GDI binder'),
    ('shared/src/apple_agx_gpuva_b1_graph.c', '0x1100010000'): (1, N, 'B1 diagnostic build'),
    ('shared/src/apple_agx_gpuva_b1_graph.c', '0x1100020000'): (1, N, 'B1 diagnostic build'),
    ('shared/src/apple_agx_gpuva_b1_graph.c', '0x15xxxxxxxx'): (2, N, 'B1 diagnostic build'),
    ('shared/src/apple_agx_gpuva_b1_graph.c', 'B1_USER_BASE'): (2, N, 'B1 diagnostic build'),
    ('shared/src/apple_agx_render_provider.c', 'APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE'): (1, C, 'provider validation'),
    ('shared/src/apple_agx_render_provider.c', 'APPLE_AGX_EXP208_ARENA_GPU_BASE'): (3, C, 'provider validation of the arena base'),
    ('shared/src/apple_agx_render_provider.c', 'ArenaGpuAddress'): (1, C, 'provider validation'),
    ('shared/src/apple_agx_render_provider.c', 'ArenaGpuBase'): (1, C, 'provider validation'),
    ('shared/src/apple_agx_render_shared_memory.c', 'ArenaGpuAddress'): (9, R, 'build arguments; command objects are copied and renamed (bind_relocation_objects)'),
    ('shared/src/apple_agx_render_template.generated.c', '0x1100010000'): (1, R, 'template layout table (object 74 original VA)'),
    ('shared/src/apple_agx_render_template.generated.c', '0x1100020000'): (1, R, 'template layout table (object 73 original VA)'),
    ('shared/src/apple_agx_render_template.generated.c', '0x15xxxxxxxx'): (84, R, 'template layout/runtime VA tables'),
    ('shared/src/apple_agx_render_template.generated.c', 'APPLE_AGX_RENDER_TEMPLATE_GPU_BASE'): (1, R, 'template base'),
    ('shared/src/apple_agx_render_template_rebase.c', '0x15xxxxxxxx'): (4, R, 'rebase root check'),
    ('shared/src/apple_agx_render_template_rebase.c', 'APPLE_AGX_RENDER_TEMPLATE_GPU_BASE'): (1, R, 'rebase'),
    ('shared/src/apple_agx_render_template_rebase.c', 'ArenaGpuAddress'): (11, R, 'rebase'),
    ('shared/src/apple_agx_submission_coordinator.c', 'APPLE_AGX_EXP208_ARENA_GPU_BASE'): (1, R, 'job parameters (relocated)'),
    ('shared/src/apple_agx_submission_coordinator.c', 'ArenaGpuAddress'): (1, R, 'job parameters (relocated)'),
}


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def references(root=AGX):
    found = collections.Counter()
    for sub in ('render-admission', 'shared'):
        for path in sorted((root / sub).rglob('*')):
            if path.suffix not in ('.c', '.h') or '/tests/' in path.as_posix():
                continue
            text = strip_comments(path.read_text(errors='replace'))
            for m in TOKENS.finditer(text):
                token = m.group(1)
                if token.startswith('0x15'):
                    token = '0x15xxxxxxxx'
                found[(path.relative_to(root).as_posix(), token)] += 1
    return found


class Context63StaticCheck(unittest.TestCase):
    def test_every_reference_is_classified(self):
        found = references()
        unknown = {k: v for k, v in found.items() if k not in ALLOWED}
        self.assertEqual(unknown, {}, 'unclassified context-63 VA references')
        changed = {k: (found.get(k, 0), ALLOWED[k][0]) for k in ALLOWED
                   if found.get(k, 0) != ALLOWED[k][0]}
        self.assertEqual(changed, {}, '(found, allowed) counts changed: reclassify')
        self.assertTrue(all(cls in (N, C, R) and reason for _, cls, reason in ALLOWED.values()))

    def test_memory_runtime_alias_mappings_are_not_in_the_g3_build(self):
        text = (RENDER / 'src/memory_runtime_windows.c').read_text()
        g3 = strip_comments(g3_only(text))
        for token in ('0x1100010000', '0x1100020000', 'fixedGpuVa',
                      'AdmissionDynamicOverlayShaderAliases',
                      'AppleAgxLocalReserveBackendOffset',
                      'APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_FIRST_OBJECT',
                      'AppleAgxUatGpuPipelineShared'):
            self.assertNotIn(token, g3)
        self.assertIn('#define ADMISSION_CONTEXT63_WINDOW_BYTES(Length) 0ULL', g3)

    def test_g3_g4_job_names_no_removed_address(self):
        ranges = ','.join('{0x%xULL,0x%xULL}' % r for r in REMOVED)
        with tempfile.TemporaryDirectory(prefix='b23-ctx63-') as tmp:
            exe = Path(tmp) / 'case'
            built = subprocess.run([
                os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-I', str(SHARED / 'include'),
                '-DREMOVED_RANGES=' + ranges,
                str(ROOT / 'tests/b23_context63_g4_job_addresses.c'),
                *(str(SHARED / 'src' / n) for n in (
                    'apple_agx_g4_builder.c', 'apple_agx_g4_submit.c',
                    'apple_agx_render_template_vm_slot.c',
                    'apple_agx_render_template.generated.c',
                    'apple_agx_relocation.c', 'apple_agx_exp208_adapter.c')),
                '-o', str(exe)], capture_output=True, text=True, timeout=180)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertRegex(ran.stdout, r'checked [1-9]\d* hits 0')


if __name__ == '__main__':
    unittest.main()
