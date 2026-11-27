"""B23: user-context isolation hardening (GPU-USER-CONTEXT-MAPPINGS-AUDIT).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- D1a: under G3 a user (non-system, non-GDI) context created without
  VirtualAddressing gets a patch-list context whose streams are not tied to
  the process graph.
- U1: a compute, prelude, present or template job whose BeginJob leased no
  VM slot (JobVmSlot 0) is built for slot 1 anyway, where another process's
  translation or no translation may be live.
- D1b: a UMD-written compute stream (mixed batch) scheduled in VM slot 63,
  the legacy KMD context that maps the local reserve and backend arena.
- D1c: context 63 mapping the whole local reserve (every process's local
  memory, the private pool, the backend arena with the firmware queue
  objects) and backend-arena shader aliases GPU-writable under G3, where no
  job runs in it.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / 'drivers/apple-agx/shared'
RENDER = ROOT / 'drivers/apple-agx/render-admission'
CC = os.environ.get('CC', 'clang')
STRICT = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def function(source, name):
    match = re.search(r'(?m)^(?:static\s+)?[A-Za-z_][\w \t\*]*\b' + re.escape(name) +
                      r'\s*\([^;{]*\)\s*\{', source)
    if match is None:
        raise AssertionError('missing function ' + name)
    depth, pos = 1, match.end()
    while depth:
        depth += {'{': 1, '}': -1}.get(source[pos], 0)
        pos += 1
    return source[match.start():pos]


def g3_only(source):
    """The source as the G3 build sees it: the '#else' branch of every
    '#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)' and the '#if' branch of
    every '#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)' removed."""
    out, pos = [], 0
    positive = '#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)\n'
    negative = '#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)\n'
    while True:
        hits = [(source.find(o, pos), o) for o in (positive, negative)]
        hits = [h for h in hits if h[0] >= 0]
        if not hits:
            out.append(source[pos:])
            return ''.join(out)
        start, opener = min(hits)
        depth, i, else_at = 1, start + len(opener), None
        while True:
            line_end = source.index('\n', i)
            line = source[i:line_end].strip()
            if line.startswith('#if'):
                depth += 1
            elif line.startswith('#endif'):
                depth -= 1
                if depth == 0:
                    break
            elif line.startswith('#else') and depth == 1:
                else_at = i
            i = line_end + 1
        if opener == positive:
            out.append(source[pos:else_at if else_at is not None else i])
            pos = i
        else:
            out.append(source[pos:start])
            pos = else_at if else_at is not None else i


def compile_run(test, case, sources, defines=(), includes=()):
    with tempfile.TemporaryDirectory(prefix='b23-') as tmp:
        d = Path(tmp)
        (d / 'case.c').write_text(case)
        cmd = [CC, *STRICT, *('-D' + x for x in defines),
               *('-I' + str(x) for x in includes),
               str(d / 'case.c'), *(str(s) for s in sources), '-o', str(d / 'case')]
        built = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        test.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        ran = subprocess.run([str(d / 'case')], capture_output=True, text=True, timeout=60)
        test.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


class G3ContextAdmission(unittest.TestCase):
    """D1a: G3 admits a context without VirtualAddressing only for the
    system (paging) and GDI contexts dxgkrnl itself creates."""

    def test_non_va_user_context_is_refused(self):
        compile_run(self, r'''
#include <assert.h>
#include "render_objects.h"
int main(void) {
  assert(AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_VIRTUAL_ADDRESSING));
  assert(AdmissionObjectsG3ContextAllowed(
      ADMISSION_CONTEXT_VIRTUAL_ADDRESSING | ADMISSION_CONTEXT_TEST));
  assert(AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_SYSTEM));
  assert(AdmissionObjectsG3ContextAllowed(
      ADMISSION_CONTEXT_SYSTEM | ADMISSION_CONTEXT_VIRTUAL_ADDRESSING));
  assert(AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_GDI));
  /* A user context without VirtualAddressing (LegacyMode/patch list). */
  assert(!AdmissionObjectsG3ContextAllowed(0u));
  assert(!AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_TEST));
  return 0;
}
''', [RENDER / 'src/objects.c'], defines=['APPLE_AGX_GPUVA_G3_QUALIFICATION'],
            includes=[RENDER / 'include'])

    def test_create_context_applies_the_rule_before_any_object(self):
        callback = function((RENDER / 'src/callbacks.c').read_text(),
                            'AdmissionDdiCreateContext')
        rule = callback.index('AdmissionObjectsG3ContextAllowed(flags)')
        self.assertLess(callback.index('ADMISSION_CONTEXT_VALID_FLAGS'), rule)
        self.assertLess(rule, callback.index('ExAllocatePool2('))
        guard = callback[:rule]
        self.assertGreater(guard.rindex('#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)'),
                           guard.rindex('#endif'))


class G3JobSlot(unittest.TestCase):
    """U1: every G3 builder takes the slot BeginJob leased; with no lease
    the build fails (receipt: BuildStep NO_JOB_SLOT and a refusal count)."""

    def test_job_slot_requires_a_lease(self):
        helper = function((RENDER / 'src/render_backend_image.c').read_text(),
                          'AdmissionBackendImageJobSlot')
        compile_run(self, r'''
#include <assert.h>
typedef unsigned int APPLE_AGX_U32; typedef unsigned char APPLE_AGX_BOOL;
#define APPLE_AGX_TRUE 1
#define APPLE_AGX_FALSE 0
#define ADMISSION_BACKEND_IMAGE_NULL ((void *)0)
#define ADMISSION_BACKEND_IMAGE_MAX_JOB_SLOT 62u
typedef struct { APPLE_AGX_BOOL Ready; APPLE_AGX_U32 BoundFence, JobVmSlot; } ADMISSION_BACKEND_IMAGE;
''' + helper + r'''
int main(void) {
  ADMISSION_BACKEND_IMAGE i = {APPLE_AGX_TRUE, 7u, 0u};
  APPLE_AGX_U32 slot = 99u;
  /* No lease: refused, and the output names no slot. */
  assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 0u);
  i.JobVmSlot = 1u; assert(AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 1u);
  i.JobVmSlot = 4u; assert(AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 4u);
  /* Another fence's slot, the legacy context 63, out-of-range values. */
  assert(!AdmissionBackendImageJobSlot(&i, 8u, &slot) && slot == 0u);
  assert(!AdmissionBackendImageJobSlot(&i, 0u, &slot));
  i.JobVmSlot = 63u; assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot));
  i.JobVmSlot = 64u; assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot));
  i.JobVmSlot = 62u; assert(AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 62u);
  i.Ready = APPLE_AGX_FALSE; assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot));
  assert(!AdmissionBackendImageJobSlot((void *)0, 7u, &slot));
  i.Ready = APPLE_AGX_TRUE; assert(!AdmissionBackendImageJobSlot(&i, 7u, (void *)0));
  return 0;
}
''', [])

    def test_builders_have_no_slot_one_fallback(self):
        text = (RENDER / 'src/backend_platform_windows.c').read_text()
        g3 = g3_only(text)
        self.assertNotRegex(g3, r'JobVmSlot\s*\?\s*\S*JobVmSlot\s*:')
        self.assertNotIn('VmSlot = ADMISSION_GPUVA_G3_JOB_VM_SLOT', g3)
        compute = function(text, 'AdmissionExternalBuildComputeJob')
        self.assertIn('AdmissionJobSlotWindows(runtime, fence, &input.VmSlot)', compute)
        build = function(text, 'AdmissionExternalBuildJob')
        self.assertGreaterEqual(build.count('AdmissionJobSlotWindows(runtime,'), 2)
        self.assertLess(build.index('AdmissionJobSlotWindows(runtime,'),
                        build.index('AdmissionBackendImageRetargetVmSlot('))
        slot = function(text, 'AdmissionJobSlotWindows')
        self.assertIn('ADMISSION_KICK_BUILD_NO_JOB_SLOT', slot)
        self.assertIn('G3JobSlotRefusals', slot)
        prepare = function(text, 'AdmissionPrepareUnmanagedInitBm')
        self.assertNotIn('ADMISSION_GPUVA_G3_JOB_VM_SLOT', prepare)

    def test_begin_job_always_publishes_the_lease(self):
        begin = function((RENDER / 'src/gpuva_g3_windows.c').read_text(),
                         'AdmissionGpuvaG3BeginJobAs')
        self.assertIn('adapter->BackendImage.JobVmSlot = process->Graph.Slot;', begin)
        self.assertNotIn('if (process->Graph.SlotTable)\n'
                         '      adapter->BackendImage.JobVmSlot', begin)


class G3NoUserStreamInContext63(unittest.TestCase):
    """D1b: no G3 builder schedules a stream in the legacy KMD context 63;
    the mixed-batch compute stream (written by the UMD) runs in the leased
    process slot or is refused."""

    def test_mixed_batch_compute_takes_the_leased_slot(self):
        text = g3_only((RENDER / 'src/backend_platform_windows.c').read_text())
        build = function(text, 'AdmissionExternalBuildJob')
        mixed = build[build.index('APPLE_AGX_WIN32_COMMAND_VERSION_MIXED_BATCH'):]
        mixed = mixed[:mixed.index('AppleAgxRenderSharedMemoryBuildCompute(')]
        self.assertNotIn('ADMISSION_MEMORY_UAT_CONTEXT', mixed)
        self.assertIn('AdmissionJobSlotWindows(runtime,Submission->Submission.Fence,'
                      '&input.VmSlot)', mixed)
        self.assertNotRegex(text, r'VmSlot\s*=\s*ADMISSION_MEMORY_UAT_CONTEXT')


class G3Context63Window(unittest.TestCase):
    """D1c: under G3 the legacy context 63 maps no part of the local reserve
    (VidMm segment 2 of every process, the private pool, the backend arena
    with the firmware queue objects) and no backend-arena shader alias; its
    TTBR pair stays published and the CPU-side VA assignment (0x1500000000,
    the backend arena GPU address the template relocations use) is kept.
    Non-G3 builds, whose template jobs run in context 63, keep the full
    window. The window behaviour itself: test_apple_agx_residency."""

    def test_memory_runtime_maps_no_local_window_under_g3(self):
        text = (RENDER / 'src/memory_runtime_windows.c').read_text()
        start = function(text, 'AdmissionMemoryRuntimeStart')
        self.assertIn('AppleAgxResidencyMap64KWindow(', start)
        self.assertNotIn('AppleAgxResidencyMap64K(', start)
        self.assertRegex(text, r'#if defined\(APPLE_AGX_GPUVA_G3_QUALIFICATION\)\n'
                               r'#define ADMISSION_CONTEXT63_WINDOW_BYTES\(Length\) 0ULL\n'
                               r'#else\n'
                               r'#define ADMISSION_CONTEXT63_WINDOW_BYTES\(Length\) \(Length\)\n'
                               r'#endif')
        destroy = function(text, 'AdmissionMemoryRuntimeDestroy')
        self.assertIn('AppleAgxResidencyUnmap64KWindow(', destroy)
        self.assertIn('Runtime->LocalWindowBytes', destroy)
        g3 = g3_only(start)
        self.assertNotIn('AppleAgxUatGpuPipelineShared', g3)
        self.assertNotIn('AdmissionDynamicOverlayShaderAliases', g3)
        self.assertIn('AppleAgxUatPublishJ313Context(', g3)


if __name__ == '__main__':
    unittest.main()
