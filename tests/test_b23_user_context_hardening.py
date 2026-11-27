"""B23: user-context isolation hardening (GPU-USER-CONTEXT-MAPPINGS-AUDIT).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- D1a: under G3 a user (non-system, non-GDI) context created without
  VirtualAddressing gets a patch-list context whose streams are not tied to
  the process graph.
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


if __name__ == '__main__':
    unittest.main()
